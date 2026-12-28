# Unity ECS(Entities) vs PlanaEngine ECS 심층 비교

> 기준: PlanaEngine `main` e128321(C++로 만들던 때).
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> 여러 엔진을 넓게 본 비교는 [GAME_ENGINE_DESIGN_COMPARISON.md](GAME_ENGINE_DESIGN_COMPARISON.md), Unreal Mass/UE6는 [UNREAL_ECS_COMPARISON.md](UNREAL_ECS_COMPARISON.md)에 있습니다.
> 두 문서에서 이미 다룬 결론(Sparse-Set 유지, 조합 쿼리 개선, 청크 단위 `ParallelEach`, 관찰자 일괄화, 프리팹 오버라이드 형식, 씬 쿠킹은 스트리밍 측정 후)은 반복하지 않고, 여기서는 Unity Entities를 기준으로 **프리팹 설계에 직접 걸리는 부분**만 깊게 봅니다.

## 0. 범위와 출처 표기

**대상**: Unity Entities 패키지(DOTS ECS).
문서 버전은 항목마다 다르며 각 주장 옆에 적습니다.
Unity는 6.4부터 ECS 패키지 버전을 에디터 버전에 맞췄고, Unity 6.6 공지 기준으로 모든 ECS 패키지가 코어 패키지가 되었습니다 [문서: 포럼 공지].

**Plana 쪽 기준**: `main` 3e09a10의 `engine/world`(`World.h`, `ComponentPool.h`, `SystemScheduler.h`), `engine/runtime/src/Runtime.cpp`, ROADMAP의 프리팹·오픈월드 스트리밍·멀티플레이.

**출처 표기**
- **[문서]**: Unity 공식 매뉴얼이나 Unity 직원의 공식 포럼 공지에서 이번에 원문을 읽고 확인한 내용.
  대부분 짧은 인용을 붙였습니다.
- **[요약]**: 공식 자료에 근거하지만 이번에 해당 페이지를 다시 읽지 않은 세부.
- **[추론]**: 문서에 직접 쓰여 있지 않고, 문서 내용과 Plana 코드에서 이끌어 낸 판단.

---

## 1. 한눈에 보기

| 구분 | Unity Entities | PlanaEngine `plana::world` |
| --- | --- | --- |
| 엔티티 핸들 | `Entity`(Index + Version). 6.x에서 `UnityEngine.Object`용 `EntityId`(8바이트)로 GameObject와 통합 진행 중 [문서] | `EntityId`(Index + Generation) + 영구 `Uuid` |
| 저장 | Archetype별 16 KiB Chunk, Chunk 안 컴포넌트별 배열(SoA) + 엔티티 배열, Chunk당 최대 128 엔티티 [문서] | 타입별 Paged Sparse-Set(`ComponentPool`, 페이지 1024칸 + 촘촘한 배열) |
| 컴포넌트 종류 | 일반, 태그, 버퍼(`DynamicBuffer`), 공유(Shared), Chunk, Enableable, Cleanup, 관리형(6.6에서 폐기 예고) [문서/요약] | 리플렉션 값 타입 하나(`ReflectableComponent` 콘셉트로 복사·이동·기본 생성 강제), 필드 플래그로 저장/검사/튜닝 구분 |
| 순회 순서 | Chunk 순서. 구조 변경에 따라 바뀜 [추론] | `Each`: 항상 EntityId 오름차순 |
| 구조 변경 | 메인 스레드 동기화 지점, 또는 `EntityCommandBuffer`로 지연 [문서/요약] | 순회 중이 아니면 즉시. 지연 명령은 `QueueDestroyEntity` 하나뿐, 단계 끝 `FlushCommands`에서 EntityId 순서로 반영 |
| 시스템 순서 | `ComponentSystemGroup` 계층 + 형제 사이 `UpdateBefore/After`, `OrderFirst/Last` [문서] | 고정 8단계 + 단계 안 `After/Before`, 동률은 등록 순서, 순환은 빌드 오류 |
| 병렬 실행 | 시스템은 메인 스레드에서 순서대로 돌며 잡을 예약하고, 잡 의존성은 접근 컴포넌트 타입으로 자동 연결 [문서] | 시스템 순차 실행. 시스템 내부만 `JobSystem::ParallelFor`(애니메이션 등) |
| 접근 선언 | 쿼리·`ComponentTypeHandle`·`[ReadOnly]`가 곧 선언, 실행 시 잡 안전 검사 [문서] | `SystemDescription::Reads/Writes` 문자열 + 디버그 실행 시 실제 접근과 비교(#64) |
| 변경 감지 | Chunk × 컴포넌트 타입마다 change version, 쓰기 접근 시 갱신 [문서] | 없음(오픈월드 ECS 규모 대응에 `SyncTransforms` dirty 플래그 예정) |
| 저작 → 런타임 | GameObject 저작 → 에디터 전용 Baking → Entity Scene 파일 [문서] | `.scene.json`을 런타임이 직접 읽음, 에셋만 Cooker가 `.passet`으로 |
| 프리팹 | 월드 안의 프리팹 엔티티(`Prefab` 태그로 쿼리 제외) + `LinkedEntityGroup` [문서] | 프리팹 계획(`.prefab.json`, 인스턴스 오버라이드) |

---

## 2. 축별 비교

### 2.1 Archetype/Chunk 메모리 레이아웃

**Unity [문서]**
- "Each chunk consists of 16 KiB."
  Chunk 하나는 "an array for each component type, plus an additional array to store the entity IDs"로 되어 있습니다([Archetypes 6.4](https://docs.unity3d.com/Packages/com.unity.entities@6.4/manual/concepts-archetypes.html)).
- "A maximum of 128 entities can fit in a chunk"([Chunk allocations 1.4](https://docs.unity3d.com/Packages/com.unity.entities@1.4/manual/performance-chunk-allocations.html)).
- 컴포넌트를 더하거나 빼면 "the world's EntityManager moves the entity to the appropriate archetype."
  엔티티가 빠진 자리는 "the last entity of the chunk is moved to fill the gap"(뒤에서 채우기).
  빈 Chunk는 해제되지만 Archetype은 "only destroyed when its world is destroyed"입니다.
- 단편화 경고: 고유 Archetype 10만 개면 "more than 1.5 GB of chunk data".
  태그 하나는 "multiplies the number of archetypes permutations you have by two"라서 Enableable 컴포넌트를, 잠깐 붙는 데이터는 동적 버퍼를 권합니다.
  공유 컴포넌트도 하위 그룹이 적을 때만 쓰라고 합니다(같은 페이지).

**Plana**
- `ComponentPool<T>`는 엔티티 Index → 촘촘한 배열 위치를 1024칸 페이지로 찾고, 데이터는 `std::vector<T>` 하나에 붙어 있습니다.
  제거도 Unity처럼 마지막 원소로 채웁니다(swap-and-pop).
- 한 타입 순회는 Unity Chunk 순회와 같은 연속 메모리 접근입니다.
  차이는 **여러 타입 조합**에서 납니다.
  Unity는 Chunk 안에서 모든 요청 타입이 같은 인덱스로 나란히 있지만, Plana는 엔티티마다 다른 풀을 sparse 조회합니다.

**판단**
- [추론] Unity 문서가 스스로 단편화(태그 순열, 공유 컴포넌트, 프리팹마다 Chunk 하나)를 관리 대상으로 경고한다는 점이 Sparse-Set 유지 결정을 뒷받침합니다.
  Plana는 런타임 전용 컴포넌트(`AnimatorRuntimeComponent` 등)를 자주 붙이고, 빈 컴포넌트를 태그로 쓰므로 Archetype 방식이면 Unity가 경고하는 패턴을 그대로 밟습니다.
- [추론] 순회 순서 차이가 더 중요합니다.
  Unity는 순회 순서가 Chunk 배치를 따르고, 구조 변경(뒤에서 채우기, Archetype 이동)으로 바뀝니다.
  Plana는 `Each`이 매번 EntityId로 정렬해 순서를 고정합니다.
  이 정렬이 지금 조합 순회의 고정 비용이지만, Plana의 결정성 원칙의 핵심이기도 합니다.
  ECS 규모 대응의 "`Each` 고정 비용 축소"(가장 작은 풀 기준, 정렬 상태 캐시)가 이 비용을 줄이는 계획이므로 추가로 제안할 것은 없습니다.

### 2.2 구조 변경과 커맨드 버퍼

**Unity [문서]**
- 여러 스레드에서 ECB에 기록하면 "the order of the commands is non-deterministic."
  해결책은 각 명령에 정수 정렬 키를 넘기는 것이고, 재생 때 "commands with larger sort keys after commands with smaller sort keys" 순서가 보장됩니다.
  병렬 잡에서는 `[ChunkIndexInQuery]`를 키로 씁니다([ECB playback 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/systems-entity-command-buffer-playback.html)).
- Enableable 컴포넌트는 "don't create structural changes"이고, 끄면 쿼리에서 빠집니다.
  병렬 잡에서 `ComponentLookup<T>.SetComponentEnabled`로 안전하게 바꿀 수 있지만 T에 대한 쓰기 권한이 필요합니다([Enableable 6.5](https://docs.unity3d.com/Packages/com.unity.entities@6.5/manual/components-enableable-use.html)).
- 6.6에서 ECB 다중 재생(`MultiPlayback`)이 폐기 예고되었습니다 [문서: 6.6 포럼 공지].

**Plana**
- `AddOrReplace`/`Remove`/`DestroyEntity`는 즉시 실행되고, 순회 중이면 어서트로 막습니다.
  지연 명령은 `QueueDestroyEntity`만 있고, `FlushCommands`가 정렬·중복 제거 후 EntityId 순서로 반영합니다.
  `Runtime`은 PostPhysics 뒤와 RenderSync 이전 각 단계 콜백 뒤에 `FlushCommands`를 부릅니다(`Runtime.cpp`).

**판단**
- [추론] 지금은 시스템이 순차 실행이라 "즉시 반영 + 순회 중 금지"로 충분합니다.
  그러나 단계 안 병렬 실행이나 청크 단위 `ParallelEach`(Unreal 비교 3장 3번)를 켜는 순간, 워커 스레드는 `AddOrReplace`·`CreateEntity`를 부를 수 없습니다(풀 벡터 재할당, `FreeIndices` 경쟁).
  Unity가 병렬 ECB에 정렬 키를 요구하는 이유가 바로 이것이고, Plana도 같은 시점에 **스폰·컴포넌트 추가/제거까지 지연 명령으로 확장**해야 합니다.
- 정렬 키는 Unity의 `ChunkIndexInQuery`보다 Plana에 맞는 것이 있습니다.
  `(시스템 실행 순번, 원본 EntityId, 엔티티 안 기록 순번)`으로 정렬하면 스레드 수·작업 분할과 무관하게 같은 결과가 나옵니다.
  새 엔티티의 `Uuid`도 이 키에서 결정적으로 만들어야 스냅샷·재실행이 맞습니다.
- Enableable은 따라가지 않습니다.
  Sparse-Set에서 컴포넌트 추가/제거는 Archetype 이동이 없어 싸고, "켜져 있지만 없는 것처럼 보이는" 세 번째 상태는 `Inspect()`와 저장 규칙을 복잡하게 합니다.

### 2.3 잡 시스템과 병렬 스케줄링

**Unity [문서]**
- 시스템의 `Dependency`는 "based on the components that each job reads and writes as you schedule jobs in a system"으로 자동 갱신됩니다.
  단, "doesn't track the dependencies that a job might have on data passed through a NativeArray or other similar containers"([Job dependencies 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/scheduling-jobs-dependencies.html)).
- 안전 검사는 "will flag all cases where the same component type is used in multiple jobs that may run concurrently"이고, 병렬 잡에서 `[ReadOnly]`가 아닌 필드는 오류입니다([Common errors 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/common-errors.html)).
- 순서 제약 `UpdateBefore/After`는 "only apply relative to direct children of the same system group"이고, `OrderFirst/OrderLast`가 우선합니다.
  제약 없는 시스템의 동률 처리 규칙과, 같은 데이터를 건드리는 순서 미지정 시스템을 경고하는 기능은 매뉴얼에 없습니다([System groups 6.5](https://docs.unity3d.com/Packages/com.unity.entities@6.5/manual/systems-update-order.html)).
- Unity 6.6 공지 댓글에서 Unity 직원은 시스템·컴포넌트 읽기/쓰기 시각화가 "Not quite" 지원된다고 답했습니다 [문서: 6.6 포럼 공지].

**구조의 핵심 [추론]**: Unity는 **시스템 순서(메인 스레드, 결정적)**와 **잡 실행(워커, 병렬)**을 분리합니다.
두 시스템이 같은 컴포넌트를 쓰면, 나중 시스템의 잡이 앞 시스템의 잡 핸들에 의존하게 연결됩니다.
즉 충돌하는 작업은 **이미 정해진 시스템 순서대로 직렬화**되고, 충돌하지 않는 작업만 겹칩니다.
그래서 Unity에는 Bevy식 "모호성"이 결과 비결정성으로 이어지지 않으며, 모호성 검사 기능이 없는 것도 이 구조 때문으로 보입니다.

**Plana**
- 단계 안 순서는 이미 결정적입니다(After/Before, 동률은 등록 순서). #64 접근 검사는 "실제로 건드린 컴포넌트 ⊆ Reads ∪ Writes"만 확인하고 읽기/쓰기를 구분하지 않습니다(`Each`이 수정 가능한 참조만 넘기기 때문).
- `World::SetResource`/`TryGetResource`는 `WorldAccessRecorder`에 기록되지 않습니다.
  `SystemDescription` 주석은 Reads/Writes에 리소스 이름도 적는다고 하지만, 검사는 컴포넌트만 봅니다.
  Unity의 "NativeContainer는 추적 안 됨"과 같은 구멍입니다.

**판단 (모호성 검사 제안을 다듬음)**
1. **결정적 병렬 실행에 모호성 검사가 필수는 아닙니다** [추론].
   Unity처럼 "해결된 순서에서 앞선 시스템과 접근이 충돌하면 의존 간선 추가"로 DAG를 만들면, 순서 미지정 쌍도 등록 순서대로 직렬화되어 순차 실행과 같은 결과가 나옵니다.
   모호성 검사는 안전장치가 아니라 **"등록 순서에 숨은 의존"을 드러내는 린트**로 위치를 바꾸는 것이 맞습니다.
   실패가 아니라 `Inspect()` 경고 + 선택적 CI 실패가 적절합니다.
2. **반대로 읽기/쓰기 구분 검증은 필수입니다** [추론].
   위 DAG는 "읽기끼리는 겹쳐도 된다"는 가정에 기대므로, `Reads`로만 선언하고 실제로 쓰는 시스템이 하나라도 있으면 경쟁 상태가 됩니다.
   구분하지 못하는 동안에는 모든 접근을 쓰기로 보고 DAG를 만들면 안전하지만 병렬성이 거의 없습니다.
   읽기 전용 접근 API(`const` 순회)가 이 둘을 가르는 선행 조건이라는 기존 판단은 유지됩니다.
3. **리소스 접근도 기록해야 합니다**.
   시스템 간 데이터가 컴포넌트 대신 리소스(`GameStepInfo`, 입력 스냅샷, 서비스 뷰)로 오가면 DAG에서 빠집니다.
   `TryGetResource`를 `WorldAccessRecorder`에 기록하고, Reads/Writes에 리소스 이름을 적게 하는 작은 변경입니다.

### 2.4 변경 필터링(Change Filtering)

**Unity [문서]**
- 시스템 업데이트 전마다 전역 버전이 증가하고, Chunk의 change version은 "the value of ...
  GlobalVersion at the time the component array was last accessed as writeable within this chunk"입니다.
  "This doesn't guarantee that anything has changed, only that it might have changed"([Version numbers 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/systems-version-numbers.html), 페이지의 일부 API 이름은 구버전).
- 변경 필터는 "applies to whole archetype chunks, and not individual entities"입니다([Query filters 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/systems-entityquery-filters.html)).

**Plana**: 범용 변경 감지가 없습니다.
관련 계획은 두 가지입니다.
변경 세트(Pending Changes)는 **편집 단위**(사람·에이전트가 바꾼 필드)를 추적하고, ECS 규모 대응의 `SyncTransforms` 증분화는 전용 dirty 플래그입니다.

**판단 [추론]**
- Unity 방식의 장점은 "쓰기 권한으로 접근했다 = 바뀌었을 수 있다"로 정의해서 값 비교 없이 거의 공짜라는 점입니다.
  이것은 2.3의 읽기/쓰기 구분과 **같은 API 변경**에 기대고 있습니다.
  수정 가능한 참조를 받는 순간이 곧 쓰기이므로, `const` 순회 API를 만들면 나중에 풀 페이지(또는 촘촘한 배열 블록)마다 쓰기 버전을 다는 것은 작은 추가입니다.
- 쓰임새는 `SyncTransforms` 증분화, `RenderSync` 추출의 부분 갱신, 멀티플레이 복제의 변경분 선별입니다.
  따라서 **지금 변경 버전을 만들 필요는 없고, 읽기 전용 API를 설계할 때 "가변 접근 = 쓰기"라는 의미를 지키게만** 하면 됩니다. dirty 플래그도 이 범용 버전으로 대체할 수 있는지 그때 보면 됩니다.
- 버전 단위가 엔티티가 아니라 블록이라는 Unity의 타협은 Plana에도 맞습니다.
  엔티티마다 버전을 두면 쓰기마다 비용이 붙고, 블록 단위면 쓰기 비용이 거의 없고 거짓 양성만 늘어납니다.

### 2.5 Baking·Subscene vs Plana 쿠킹

**Unity [문서]**
- 저작 데이터는 "designed for humans to interact with", 런타임 데이터는 "designed for computers to process".
  "Baking only happens in the Editor and never in-game, just like asset importing"([Baking overview 1.2](https://docs.unity3d.com/Packages/com.unity.entities@1.2/manual/baking-overview.html)).
- 열린 Subscene은 메모리 안에서 바뀐 엔티티만 다시 굽는 증분 Baking을 하지만, 결과가 전체 Baking과 다를 수 있습니다: "The ordering of entities is different, as is the size of the entities"(같은 페이지).
- 닫힌 Subscene은 비동기로 로드되어 "take a few frames to become available"이고, 빌드에서는 모든 Subscene이 닫힌 것처럼 동작합니다([Subscenes 1.3](https://docs.unity3d.com/Packages/com.unity.entities@1.3/manual/conversion-subscenes.html)).
- 6.6에서 `EntitySceneImporterDeterminismChecker.Check()`가 추가되어, Subscene을 두 번 새로 가져와 결과 해시를 비교합니다 [문서: 6.6 포럼 공지].

**Plana**: 컴포넌트 하나가 저작과 런타임 모두의 형식입니다(필드 플래그로 저장 여부 구분).
씬은 JSON 그대로 로드되고, Hot Reload는 `Uuid`로 엔티티를 맞춰 바뀐 필드만 적용합니다.
Cooker는 에셋만 다룹니다.

**판단 [추론]**
- Unity가 저작/런타임을 나눈 대가는 Baker 코드, 증분과 전체 결과의 불일치, 그리고 그것을 잡기 위한 결정성 검사기입니다.
  Plana는 에이전트가 **런타임 월드를 직접 패치하고 같은 필드를 저장**하는 구조라서, 저작 형식을 따로 두면 통일 편집 모델(변경 세트 → Patch-Back)이 두 형식 사이 변환을 거쳐야 합니다.
  저작=런타임 컴포넌트 원칙은 유지하는 것이 맞습니다.
- 씬 바이너리 쿠킹은 기존 결론대로 스트리밍 측정 후입니다.
  다만 그때 지킬 조건 두 가지를 미리 적어 둡니다.
  (1) 쿠킹 결과는 JSON의 순수 함수이고 엔티티 생성 순서(=EntityId 순서)가 JSON 로드와 같아야 합니다.
  Unity의 "증분은 순서가 다르다"를 Plana가 허용하면 같은 씬이 로드 경로에 따라 다른 시뮬레이션을 냅니다.
  (2) Unity 6.6 검사기처럼 "두 번 쿠킹 → 해시 비교"와 "JSON 로드 vs 바이너리 로드 → 월드 스냅샷 비교"를 CTest로 둡니다.

### 2.6 프리팹

**Unity [문서]**
- 프리팹은 Baking 후 월드 안의 **프리팹 엔티티**가 되며 `Prefab` 태그가 "excludes them from queries by default"입니다.
  자식은 `LinkedEntityGroup`에 "all children within the prefab in a flat list"로 담깁니다([Prefabs in baking 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/baking-prefabs.html)).
- `Instantiate`와 `DestroyEntity`는 그룹 전체에 적용되고, 그룹은 "doesn't process LinkedEntityGroup instances recursively"이라 중첩을 피하라고 합니다([Linked entity groups 1.4](https://docs.unity3d.com/Packages/com.unity.entities@1.4/manual/linked-entity-group.html)).
- `EntityPrefabReference`는 프리팹을 별도 Entity Scene 파일로 만들어, 쓰기 전에 로드 요청 → 결과 컴포넌트 확인 → 인스턴스화 순서를 밟습니다(같은 Prefabs 페이지).
- 서로 다른 Archetype의 프리팹은 각각 16 KiB Chunk 하나를 차지합니다([Chunk allocations 1.4](https://docs.unity3d.com/Packages/com.unity.entities@1.4/manual/performance-chunk-allocations.html)).

**Plana 프리팹 계획**: `.prefab.json` 스폰, 인스턴스별 컴포넌트 오버라이드, 비파괴 핫리로드, 인스턴스 수정은 씬 오버라이드로 저장, 원본은 `prefab.apply`로만 수정.
오버라이드 단위는 "엔티티 UUID + 필드 경로"(기존 문서에서 확인).

**프리팹 설계 때 정할 것 [추론]** (ROADMAP에 아직 세부가 없는 항목)
1. **템플릿을 월드 밖에 둡니다.**
   Unity는 템플릿이 월드에 있어 모든 쿼리가 `Prefab` 태그를 제외해야 하고 `IncludePrefab` 같은 예외 옵션이 생깁니다.
   Plana는 `world_query`, `Inspect()`, 씬 저장, 접근 검사가 모두 월드 전체를 보므로, 템플릿은 에셋 캐시의 JSON으로 두고 스폰할 때만 엔티티로 펼치는 편이 단순합니다.
2. **인스턴스 엔티티의 Uuid 규칙이 오버라이드 저장의 핵심입니다.**
   오버라이드가 "엔티티 UUID + 필드 경로"로 저장된다면, 인스턴스 안 자식 엔티티의 Uuid는 씬 파일에 따로 저장되지 않아도 **다시 로드할 때마다 같아야** 합니다.
   `인스턴스 Uuid = Hash(인스턴스 루트 Uuid, 프리팹 안 로컬 Uuid)`처럼 결정적으로 만들면, 오버라이드 키·`EntityRef`·`ParentUuid`가 모두 재로드와 재쿠킹에 안정적입니다.
   프리팹 내부 참조(`ParentUuid`, `EntityRef` 필드)는 스폰 때 같은 규칙으로 바꿉니다(Unity `Instantiate`의 그룹 내부 참조 재매핑에 해당, 이번에 해당 문서 문장은 확인하지 못함).
3. **인스턴스 단위 파괴.**
   지금 `DestroyEntity`는 해당 엔티티만 지웁니다.
   `entity_despawn`가 프리팹 인스턴스 루트에 오면 그룹 전체를 `QueueDestroyEntity`로 지우는 규칙과, 인스턴스 소속을 기록하는 런타임 전용 컴포넌트(Unity `LinkedEntityGroup` 역할)가 필요합니다.
4. **중첩은 스폰 때 평탄화.**
   Unity도 그룹을 재귀 처리하지 않습니다.
   중첩 프리팹은 스폰 시 하나의 평평한 그룹으로 펼치고, 오버라이드 경로만 중첩 구조를 기억하게 하면 런타임은 단순하게 유지됩니다.

### 2.7 디버깅·관찰 도구

**Unity [문서]**
- Entities Journaling은 월드·엔티티 생성/파괴, 시스템·컴포넌트 추가/제거, 컴포넌트 데이터 쓰기를 기록하고, 레코드마다 "The executing system"과 ECB의 경우 "The origin system"을 남깁니다.
  쓰기는 `GetComponentDataRW` 호출로 추정하므로 "likely the system that performed the data change"라고 단서를 붙입니다.
  메모리는 고정 크기 링 버퍼입니다([Journaling 1.0](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/entities-journaling.html)).
- 6.6에서 디버그·수집 검사 빌드에서만 도는 `IDebugOnAdded`/`IDebugOnRemoved` 콜백이 추가되었습니다 [문서: 6.6 포럼 공지].

**Plana**: `SystemScheduler::Inspect()`가 시스템별 시간과 `undeclared_access`를, `world_query`·`subsystem_inspect`·`sim_step observe`가 상태를 보여 줍니다.
"이 값을 마지막으로 바꾼 시스템이 누구냐"는 지금 답할 수 없습니다.

**판단 [추론]**: 에이전트 디버깅에서 가장 비싼 질문이 "누가 이 값을 바꿨나"입니다. #64의 `WorldAccessRecorder`가 이미 시스템 실행 구간마다 접근을 기록하므로, 읽기 전용 API가 생겨 쓰기 접근을 구분할 수 있게 되면 디버그 빌드에서 `(틱, 시스템, 컴포넌트, 엔티티)` 링 버퍼를 남기고 MCP로 조회하는 것은 작은 확장입니다.
우선순위는 낮고, 2.3의 읽기/쓰기 구분 뒤에 붙이는 선택 항목입니다.

---

## 3. 따라가지 않을 것

| Unity 기능 | 이유 |
| --- | --- |
| Archetype/Chunk 저장 | Unity 문서 스스로 단편화를 경고. Plana는 런타임 컴포넌트·태그 추가/제거가 잦음. ECS 규모 대응의 쿼리 개선이 먼저(기존 결론) |
| 공유 컴포넌트(Shared) | 값마다 Chunk를 나누는 기능이라 Sparse-Set에선 의미가 없음. 공유 값은 `ProfileTuningStore` 프로필 참조로 충분 |
| Enableable 컴포넌트 | Sparse-Set 추가/제거가 싸서 필요 없음. "있지만 꺼짐" 상태는 저장·`Inspect()` 규칙을 늘림 |
| 관리형 컴포넌트 | Unity도 6.6에서 폐기 예고. Plana는 `ReflectableComponent` 콘셉트로 이미 값 타입만 허용 |
| 저작/런타임 컴포넌트 분리(Baker) | 통일 편집 모델과 충돌(2.5) |
| 월드 안 프리팹 템플릿 | 모든 쿼리·저장에 예외가 생김(2.6) |

---

## 4. Plana에 주는 제안과 ROADMAP 대조

ROADMAP과 대조한 결과입니다.
"이미 계획됨"은 새로 제안하지 않습니다.

| # | 항목 | ROADMAP 상태 | 제안 시점 |
| --- | --- | --- | --- |
| 1 | 읽기 전용 접근 API(`const` 순회) + #64 검사의 읽기/쓰기 구분 | 없음(이전 비교 문서에서 제안, 사용자 결정 대기) | ECS 벤치마크와 함께. 2.3의 병렬 DAG, 2.4 변경 버전, 2.7 기록의 공통 선행 조건 |
| 2 | 리소스 접근 기록(`TryGetResource` → `WorldAccessRecorder`) | 없음 | 1번과 함께. 작은 변경 |
| 3 | 모호성 검사의 위치 조정: 안전장치가 아니라 린트(경고 + 선택적 CI 실패). 병렬 DAG는 "해결된 순서 + 충돌 간선"으로 결정성 확보 | 없음(이전 문서에서 "모호하면 실패" 기본값으로 제안) | 1번 뒤, 단계 안 병렬 실행 전 |
| 4 | 지연 명령 확장: 스폰·컴포넌트 추가/제거, 정렬 키 `(시스템 순번, EntityId, 기록 순번)`, 새 Uuid 결정적 생성 | 없음 | 단계 안 병렬 실행 또는 `ParallelEach`를 켜기 전 |
| 5 | 프리팹: 템플릿은 월드 밖, 인스턴스 Uuid = Hash(루트, 로컬), 내부 참조 재매핑, 인스턴스 단위 파괴, 중첩 평탄화 | 프리팹 자체는 계획됨, 이 세부는 없음 | 프리팹 설계 때 |
| 6 | 블록 단위 쓰기 버전(변경 필터) | `SyncTransforms` dirty만 계획 | dirty 플래그 구현 때 범용화 검토. 그 전에는 1번 API 의미만 지킴 |
| 7 | 씬 바이너리 쿠킹 시 순서 동일성 + 이중 쿠킹 해시 검사 | 씬 쿠킹 자체가 스트리밍 측정 후 판단(기존 결론) | 씬 쿠킹을 하게 될 때만 |
| 8 | 디버그 쓰기 기록(누가 바꿨나) | 없음 | 선택. 1번 뒤 |

---

## 5. 미확인 목록

- 제약 없는 시스템의 정렬 동률 규칙: 6.5 매뉴얼에 없습니다.
  소스 코드(`ComponentSystemSorter`)를 이번에 읽지 않았습니다.
- 두 시스템이 같은 컴포넌트에 쓸 때 잡 의존이 "시스템 업데이트 순서대로" 연결된다는 점: `Dependency` 문서의 "reads and writes" 설명과 안전 검사 동작에서 추론했으며, 이를 명시한 문장은 확인하지 못했습니다(2.3 [추론]).
- Enableable 상태의 저장 방식(Chunk별 비트마스크 여부)과 `SetComponentEnabled`가 change version을 올리는지: 6.5 문서에 없습니다.
- 구조 변경이 동기화 지점이 되어 실행 중인 잡을 기다린다는 세부: 이번에 해당 페이지를 다시 읽지 않았습니다 [요약].
- `Instantiate` 때 그룹 내부 엔티티 참조 재매핑: 1.4 Linked entity groups 페이지에는 설명이 없습니다.
- Version numbers 페이지는 1.0 문서이고 일부 API 이름이 구버전입니다. 6.x에서 의미가 같은지는 확인하지 않았습니다.
- Journaling: 1.0 문서만 있고 6.5 매뉴얼에서 페이지를 찾지 못했습니다. 6.x에서 유지되는지 미확인입니다.
- 6.6 공지의 이후 진행(GameObject를 엔티티로 다루는 계획, 물리·넷코드 코어 패키지화)은 1페이지만 읽었습니다.

---

## 참고 자료

**Unity Entities 매뉴얼**
- [Archetypes concepts (6.4)](https://docs.unity3d.com/Packages/com.unity.entities@6.4/manual/concepts-archetypes.html)
- [Manage chunk allocations (1.4)](https://docs.unity3d.com/Packages/com.unity.entities@1.4/manual/performance-chunk-allocations.html)
- [Entity command buffer playback (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/systems-entity-command-buffer-playback.html)
- [Version numbers (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/systems-version-numbers.html), [EntityQuery filters (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/systems-entityquery-filters.html)
- [Job dependencies (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/scheduling-jobs-dependencies.html), [Common errors (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/common-errors.html)
- [System groups (6.5)](https://docs.unity3d.com/Packages/com.unity.entities@6.5/manual/systems-update-order.html)
- [Enableable components intro (6.5)](https://docs.unity3d.com/Packages/com.unity.entities@6.5/manual/components-enableable-intro.html), [Use enableable components (6.5)](https://docs.unity3d.com/Packages/com.unity.entities@6.5/manual/components-enableable-use.html), [Structural changes and enableable components (6.5)](https://docs.unity3d.com/Packages/com.unity.entities@6.5/manual/structural-changes-enableable-components.html)
- [Baking overview (1.2)](https://docs.unity3d.com/Packages/com.unity.entities@1.2/manual/baking-overview.html), [Subscenes (1.3)](https://docs.unity3d.com/Packages/com.unity.entities@1.3/manual/conversion-subscenes.html)
- [Prefabs in baking (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/baking-prefabs.html), [Linked entity groups (1.4)](https://docs.unity3d.com/Packages/com.unity.entities@1.4/manual/linked-entity-group.html)
- [Entities Journaling (1.0)](https://docs.unity3d.com/Packages/com.unity.entities@1.0/manual/entities-journaling.html)

**Unity 공식 포럼 공지(직원 작성)**
- [ECS Development Status - December 2025](https://discussions.unity.com/t/ecs-development-status-december-2025/1699284/1)
- [ECS Development Status for Unity 6.6](https://discussions.unity.com/t/ecs-development-status-for-unity-6-6/1724480)
