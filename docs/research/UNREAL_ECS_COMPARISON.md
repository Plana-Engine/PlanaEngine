# 언리얼 엔진 vs PlanaEngine ECS 구조 비교

> 기준: PlanaEngine `main` e128321.
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> 언리얼 쪽은 UE5 공개 문서 기준이고, UE6는 Epic 1차 출처로 확인된 내용만 "확인", 나머지는 "미확인"으로 표시합니다.

## 1. 세 모델 한눈에 보기

| 구분 | UE Actor / UActorComponent | UE Mass Entity | PlanaEngine `plana::world` |
| --- | --- | --- | --- |
| 단위 | `AActor`(UObject) + 컴포넌트 객체 | 정수 핸들 엔티티 + Fragment 구조체 | 세대형 `EntityId` + `Uuid` + 값 타입 컴포넌트 |
| 저장 방식 | 객체마다 힙 할당, 가상 함수 | Archetype(컴포넌트 조합)별 Chunk에 SoA로 묶음 | 타입별 Paged Sparse-Set(`ComponentPool`, 촘촘한 배열) |
| 로직 위치 | 객체의 `Tick()`·이벤트(상태+로직 한 몸) | `UMassProcessor`(쿼리 단위 일괄 처리) | `SystemDescription` 시스템(이름·단계·After/Before) |
| 순서 | Tick Group(PrePhysics…PostUpdateWork) + 틱 선행 조건 | Processing Phase + `ExecutionOrder`(그룹·Before/After) | 고정 8단계 + 단계 안 After/Before |
| 병렬 | 대부분 게임 스레드, 일부 컴포넌트만 워커 틱 | 쿼리 읽기/쓰기 요구사항으로 의존 그래프 자동 생성 → 병렬 실행 가능 | `Reads`/`Writes` 선언은 있으나 아직 순차 실행(예약 필드) |
| 태그 | Actor Tags(`FName` 배열, 조회용) | `FMassTag`(크기 0, Archetype만 바꿈) | 전용 태그 개념 없음(빈 컴포넌트로 표현 가능) |
| 공유 데이터 | 데이터 에셋/CDO 참조 | Shared / Const Shared Fragment(여러 엔티티가 한 값 공유), Chunk Fragment | 이름 있는 프로필(`ProfileTuningStore`)을 컴포넌트가 이름으로 참조 |
| 구조 변경 | 즉시 | `FMassCommandBuffer`로 지연 후 일괄 반영 | 지연 명령 버퍼(`FlushCommands`, EntityId 순서로 결정적 반영) |
| 반응 훅 | `BeginPlay`/`EndPlay`, 델리게이트 | Observer Processor(Fragment/Tag 추가·제거 시 일괄 실행) | 풀별 `OnConstruct`/`OnRemove`, 엔티티 생성/파괴 구독(즉시 콜백) |
| 저작 | 에디터 배치, Blueprint, Details 패널 | Entity Config 에셋의 Trait 묶음, Spawner | 에이전트(MCP)가 `.scene.json` 편집, DevTools 미세 조정 |
| 저장 | UPROPERTY 태그 직렬화, CDO/아키타입 대비 차이만 저장, OFPA | 기본 씬 저장 경로 없음(런타임 스폰 중심) | 필드 플래그(`Serializable` 등) 기반 JSON, 트랜잭션 패치, 필드 단위 Patch-Back(M13) |

## 2. 영역별 비교

### 2.1 저장·순회 성능
- **Actor**: 객체가 힙에 흩어져 있고 `Tick()`이 가상 호출이라 수천 개 이상에서 캐시 미스와 틱 오버헤드가 큽니다.
  Epic도 군중·교통처럼 수가 많은 대상은 Mass로 옮겼습니다(City Sample).
- **Mass**: 같은 조합의 엔티티가 Chunk에 연속으로 있어 쿼리가 Chunk 단위로 배열을 그대로 훑습니다.
  대신 컴포넌트/태그 추가·제거는 엔티티를 다른 Archetype으로 옮기는 비용이 들어 명령 버퍼로 모아 처리합니다.
- **Plana**: 한 타입만 도는 순회는 Mass와 비슷하게 빠릅니다.
  여러 타입 조합 순회(`World::Each`)는 매 호출 후보 벡터 할당, EntityId 정렬, 엔티티마다 다른 풀 조회를 해서 Mass보다 불리합니다.
  반대로 런타임 컴포넌트를 자주 붙였다 떼는 경우(진행 중인 숨은 상태 → 컴포넌트 이전)는 Sparse-Set이 유리합니다.
- **판단**: 이미 정한 대로 Sparse-Set 유지가 맞습니다.
  병목은 저장 방식이 아니라 조합 쿼리 구현이므로, 그 부분만 고치면 Mass와의 차이 대부분이 사라집니다.

### 2.2 스케줄링·병렬화
- **Actor**: Tick Group과 선행 조건으로 순서를 정하지만, 대부분 게임 스레드에서 돕니다.
  순서가 객체 간 숨은 의존으로 퍼지기 쉽습니다.
- **Mass**: 프로세서가 쿼리로 어떤 Fragment를 읽고 쓰는지 선언하면, 엔진이 그 정보로 의존 그래프를 만들고 충돌 없는 프로세서를 병렬로 돌립니다.
  접근 선언이 곧 코드의 쿼리이므로 선언과 실제가 어긋나기 어렵습니다.
- **Plana**: 8단계 + After/Before 구조는 Mass의 Phase + ExecutionOrder와 거의 같은 모양이고, 순서가 명시적이고 결정적이라는 점은 더 엄격합니다.
  차이는 `Reads`/`Writes`가 사람이 적는 문자열이라 실제 접근과 어긋나도 아무도 모른다는 점입니다.
- **판단**: 병렬 실행을 켜기 전에, 선언과 실제 접근이 맞는지부터 검사해야 합니다(아래 3장 2번).

### 2.3 게임플레이 작성 편의
- **Actor**: 플레이어, 문, 차량처럼 하나뿐인 객체는 상태와 로직이 한 클래스에 있어 사람이 이해하기 쉽습니다.
  대신 상속 계층과 숨은 상태가 쌓입니다.
- **Mass**: 대량 처리에는 강하지만 Fragment·Trait·Processor·Observer로 로직이 흩어져 일회성 게임플레이에는 번거롭습니다.
  그래서 UE5에서는 Mass와 Actor를 섞어 쓰고, LOD에 따라 Actor ↔ ISM 표현을 바꿉니다(Mass Representation).
- **Plana**: 엔진과 게임 모두 하나의 실행 모델(시스템)만 쓰고 상속은 인터페이스만 허용해서, Actor 쪽의 숨은 상태 문제가 구조적으로 막혀 있습니다.
  코드는 AI가 작성하므로 "로직이 여러 파일에 흩어진다"는 Mass의 단점은 사람만큼 크지 않고, 오히려 `Inspect()`로 시스템·컴포넌트를 한 번에 볼 수 있다는 점이 AI에게 유리합니다.

### 2.4 직렬화
- **Actor**: UPROPERTY 리플렉션 + 아키타입(CDO·Blueprint 기본값) 대비 바뀐 값만 저장하는 방식이 핵심입니다.
  World Partition에서는 Actor 하나당 파일 하나(OFPA)로 병합 충돌을 줄입니다.
- **Mass**: 레벨 저장·로드 경로가 사실상 없고, Spawner와 Config 에셋에서 런타임에 만들어 냅니다.
  저장 게임은 프로젝트가 직접 구현해야 합니다.
- **Plana**: 이 영역은 Plana가 가장 앞서 있습니다.
  `Uuid` 기반 참조, 필드 플래그로 저장/검사/튜닝 대상 분리, 선검증 후 원자적 적용, 롤백, 에이전트 JSON 패치가 모두 같은 리플렉션 위에 있습니다.
  M13의 "저장 안 된 변경 → 필드 단위 저장"은 UE의 "아키타입 대비 차이만 저장"과 같은 방향입니다.

### 2.5 도구
- **Actor**: Details 패널, 아웃라이너, Blueprint 디버거, Live Coding까지 사람이 쓰는 도구가 가장 풍부합니다.
- **Mass**: Mass Debugger 창, Gameplay Debugger 카테고리, 콘솔 명령 정도로, Actor보다 들여다보기가 어렵습니다.
- **Plana**: 사람용 저작 UI는 만들지 않기로 했고(DevTools는 디버그 도구), 대신 `Inspect()` JSON, MCP 명령, `sim_step observe`처럼 에이전트가 읽고 조작하는 도구가 1급입니다.
  목표가 다르므로 UE 수준의 에디터를 따라갈 필요는 없습니다.

## 3. Plana에 가져올 점

1. **조합 쿼리 개선(M12 초 ECS 벤치마크 직후, 이미 제안된 항목)**: 쿼리 결과 캐시, 가장 작은 풀을 기준으로 순회, 매 호출 할당·정렬 제거, 자주 쓰는 조합은 EnTT식 그룹.
   Archetype 전환은 벤치마크가 계속 나쁠 때만 검토합니다.
2. **`Reads`/`Writes` 자동 검사(병렬 실행보다 먼저, 완료: PR #64)**: Mass는 쿼리가 곧 접근 선언입니다.
   Plana는 디버그 빌드에서 시스템 실행 중 실제로 건드린 풀을 기록해 선언과 비교하고, 어긋나면 CI에서 실패시키면 됩니다.
   이게 맞아야 나중에 같은 단계 안 시스템을 안전하게 병렬로 돌릴 수 있습니다.
3. **청크 단위 병렬 순회**: Mass처럼 한 시스템 안에서 엔티티를 덩어리로 나눠 `JobSystem`에 넘기는 `ParallelEach` 계열을 추가합니다.
   결정성은 "덩어리 안 처리는 독립, 결과 반영은 EntityId 순서"로 지킵니다.
   M19·M20 대량 엔티티 전에 필요합니다.
4. **공유 데이터 = 프로필**: Mass의 Const Shared Fragment는 Plana의 `ProfileTuningStore` 프로필 참조와 같은 개념입니다.
   새 도메인도 "엔티티마다 복사" 대신 프로필 이름 참조를 기본으로 유지합니다.
5. **관찰자(Observer)를 지연·일괄 방식으로**: 지금의 `OnConstruct`/`OnRemove`는 즉시 콜백이라 순서가 구조 변경 위치에 따라 달라질 수 있습니다.
   Mass처럼 명령 버퍼 반영 직후 한 번에 실행하고, 그 목록을 `Inspect()`에 노출하는 방향을 검토합니다.
6. **프리팹 = Trait 묶음 + 차이 저장(M12 프리팹 설계 때)**: Mass Entity Config의 Trait 묶음과 UE의 아키타입 대비 차이 저장을 합친 형태가 Plana의 프리팹(컴포넌트 JSON 묶음 + 인스턴스 오버라이드)과 잘 맞습니다.
   인스턴스는 프리팹과 다른 필드만 저장합니다.
7. **처리 LOD(M20 살아있는 오픈월드)**: Mass LOD처럼 먼 NPC·차량은 업데이트 빈도를 낮추고 표현을 단순화하는 "처리 LOD" 컴포넌트와 시스템을 둡니다.
   저장 방식 변경 없이 순회 대상만 줄입니다.
8. **태그는 빈 컴포넌트로 충분**: Sparse-Set에서는 태그도 풀 하나라 Mass처럼 Archetype 이동 비용이 없습니다.
   별도 태그 개념은 만들지 않습니다.

## 4. UE6(Scene Graph)와 Plana 비교

> UE6는 아직 출시 전이므로, 엔티티·컴포넌트 모델은 Epic이 "UE6 게임플레이의 기반"이라고 밝힌 Scene Graph의 현재 UEFN 공식 문서(Beta)를 기준으로 합니다.
> UE6에서 세부가 바뀔 수 있습니다.

### 4.1 Epic 공식 출처로 확인된 것
- **방향**: "UE6 will include an entirely new gameplay framework known collectively as Scene Graph, built from scratch on Verse."
  ([The Road to UE6](https://www.unrealengine.com/news/the-road-to-ue-6))
- **Actor·Blueprint 제외(11월 갱신)**: "UE6, including UE6 Early Access, won't include Blueprints or the Actor Gameplay Framework."
  "Gameplay will be built in Verse and on the new Scene Graph framework." 6월에는 공존한다고 했던 것을 바꾼 것입니다.
  같은 글에서 Fortnite 배틀로얄의 Blueprint 2만여 개를 AI로 Verse 약 300만 줄로 옮긴 실험을 밝혔고, 성능·메모리·구조는 아직 검증 중이라고 했습니다.
  UE5 프로젝트 전환은 AI가 크게 돕거나 자동화할 것으로 "예상"한다는 수준입니다.
  ([An update on Blueprints and the path to UE6](https://www.unrealengine.com/news/an-update-on-blueprints-and-the-path-to-ue6))
- **실행 모델**: Verse 함수는 원자적 트랜잭션으로 실행되어 롤백·재시뮬레이션이 가능하고, Verse에서 부르는 C++에도 트랜잭션 의미가 적용됩니다.
  현재 Verse는 단일 스레드이며, 트랜잭션을 여러 스레드에서 자동 병렬 실행하는 것은 앞으로의 과제라고 했습니다.
  Early Access는 2027년 말 목표입니다.
  (The Road to UE6)
- **엔티티**: "Entities are hierarchical."
  부모가 자식 엔티티·컴포넌트의 수명을 관리하고, 모든 엔티티는 기본으로 transform 컴포넌트를 가집니다.
  `entity`를 상속한 클래스가 프리팹이며, Epic은 엔티티 클래스에 코드를 넣지 말고 로직은 컴포넌트에 두라고 권합니다.
  ([entity API](https://dev.epicgames.com/documentation/uefn/verse-api/versedotorg/scenegraph/entity), [Components](https://dev.epicgames.com/documentation/en-us/uefn/components-in-unreal-editor-for-fortnite))
- **컴포넌트**: 데이터와 동작을 함께 가진 Verse 클래스입니다.
  같은 클래스(또는 하위 클래스)는 엔티티당 하나만 붙일 수 있습니다.
  생명주기는 `OnAddedToScene` → `OnBeginSimulation` → `OnSimulate`(suspends, 비동기) → `OnEndSimulation` → `OnRemovingFromScene`이고, 매 프레임 실행되는 pre-physics/post-physics 틱 이벤트가 있습니다.
  컴포넌트 로직은 편집 모드에서도 실행됩니다.
  ([Creating Your Own Component](https://dev.epicgames.com/documentation/fortnite/creating-your-own-component-using-verse-in-unreal-editor-for-fortnite))
- **조회·통신**: `FindDescendantEntitiesWithComponent` 같은 계층 탐색 쿼리(`<transacts>`)와, 계층을 따라 위·아래로 전파되는 Scene Events(`SendUp`/`SendDown`, `OnReceive`에서 소비하면 전파 중단)를 씁니다.
  Epic은 플레이 중 넓은 계층 탐색을 피하고 초기화 때 참조를 캐시하라고 권합니다.
  ([Scene Events](https://dev.epicgames.com/documentation/fortnite/scene-events-in-unreal-editor-for-fortnite), [Best Practices](https://dev.epicgames.com/documentation/uefn/scene-graph-best-practices-in-fortnite))
- **프리팹**: 엔티티·컴포넌트 계층을 담는 에셋이고, 수정하면 모든 인스턴스에 반영됩니다.
  인스턴스 오버라이드는 컴포넌트 단위입니다.
  ([Prefabs](https://dev.epicgames.com/documentation/uefn/prefabs-and-prefab-instances-in-unreal-editor-for-fortnite))

### 4.2 확인되지 않은 것(추정·제3자 주장)
- **"UE6는 ECS다"**: 읽은 Epic 문서 어디에도 Scene Graph를 ECS라고 부르거나, Archetype·Chunk 같은 데이터 지향 저장 방식을 언급한 곳이 없습니다.
  일부 매체의 해석입니다.
- **Mass Entity와의 관계**: Epic 문서에 언급이 없습니다.
  제3자 글(Keywords Studios)이 Mass를 "현재의 대규모 ECS"로 Scene Graph와 나란히 다룰 뿐, 둘의 관계는 공식 미확인입니다.
- **C++의 역할**: "C++는 하위 계층에 남는다"는 보도가 있지만, 11월 Epic 글에는 C++ 언급이 없습니다. 6월 글의 "Verse가 C++를 트랜잭션화한다"는 문장만 확인됩니다.
- **저장·직렬화 방식, 멀티스레드 시점**: 공식 정보가 없습니다.

### 4.3 비교

| 구분 | UE6 Scene Graph(UEFN 문서 기준) | PlanaEngine |
| --- | --- | --- |
| 엔티티 구조 | 계층 트리가 기본, 부모가 자식 수명 관리 | 평평한 엔티티 + `TransformComponent::ParentUuid`로 선택적 계층 |
| 로직 위치 | 컴포넌트 안(Verse 클래스, 생명주기·틱 메서드) | 컴포넌트는 값 타입 데이터만, 로직은 시스템(`SystemDescription`) |
| 실행 순서 | 컴포넌트별 틱 이벤트 + 비동기 `OnSimulate`, 컴포넌트 간 순서 규칙은 문서에 없음 | 고정 8단계 + After/Before, 결정적 순서 |
| 조회 | 계층 탐색 쿼리, 비용 때문에 캐시 권장 | 컴포넌트 조합 쿼리(`Each`), 계층과 무관 |
| 통신 | Scene Events(계층을 따라 위·아래 전파) | 컴포넌트 필드 + World 리소스, 엔티티 참조는 `EntityRef`(Uuid) |
| 상태 안전성 | Verse 트랜잭션: 실패 시 자동 롤백 | 에이전트·편집 패치의 선검증 + 원자적 적용, 시뮬레이션 자체는 롤백 없음 |
| 동시성 | 현재 단일 스레드, 자동 병렬화는 계획 | 현재 순차, 병렬화 전제인 접근 선언 검사 완료(PR #64) |
| 프리팹 | 계층 에셋 + 컴포넌트 단위 오버라이드 | M12 예정(컴포넌트 JSON 묶음 + 필드 단위 저장) |
| 편집 중 실행 | 컴포넌트 로직이 편집 모드에서도 실행 | M13 DevTools 편집 모드 예정 |

**핵심 차이**: 확인된 범위에서 UE6 Scene Graph는 Actor를 대체하는 "계층형 엔티티 + 로직을 가진 컴포넌트" 모델입니다.
데이터와 로직을 분리하는 ECS라기보다, Unity의 GameObject/MonoBehaviour나 UE5의 Actor Component에 가깝고, 그 위에 Verse 트랜잭션을 더한 형태입니다.
Plana는 데이터(컴포넌트)와 로직(시스템)을 분리한 ECS입니다.
대량 처리 방식(Mass 같은 것)이 UE6에서 어떻게 될지는 공식 정보가 없습니다.

### 4.4 Plana에 주는 시사점
1. **방향은 유지**: UE6도 상속형 Actor를 버리고 조합형 엔티티·컴포넌트로 갑니다.
   Plana가 상속을 인터페이스로 제한하고(AGENTS 규칙 `interface-only-inheritance`) 숨은 상태를 컴포넌트로 옮긴 방향과 같습니다.
2. **로직을 컴포넌트에 넣지 않는 것은 유지**: Scene Graph는 컴포넌트마다 틱과 비동기 로직을 가지는데, Epic 스스로 계층 탐색과 이벤트 전파 비용을 경고하고 있고, 컴포넌트 간 실행 순서도 문서화돼 있지 않습니다.
   Plana의 시스템 + 명시적 순서 방식은 결정성, 대량 처리, AI가 `Inspect()`로 한눈에 읽는 데 유리하므로 바꿀 이유가 없습니다.
3. **트랜잭션 실행은 참고할 만함**: Verse는 실패한 게임플레이 코드가 상태를 절반만 바꾸고 남는 일을 언어 차원에서 막습니다.
   Plana는 에이전트 패치에만 이 보장이 있습니다.
   시스템 단위로 같은 보장을 하려면 실행 전 스냅샷이 필요해 비용이 크므로 지금 도입할 일은 아닙니다.
   다만 M21 멀티플레이 롤백이나 Fast Restart를 설계할 때 "틱 단위 스냅샷·복원"을 같은 문제로 묶어 검토할 가치가 있습니다.
4. **계층 이벤트는 필요할 때만**: Scene Events 같은 계층 전파는 UI·상호작용처럼 트리 구조가 자연스러운 곳에서 편합니다.
   Plana에서는 M15 자체 ECS UI와 M14 상호작용 설계 때 필요성을 보고, 월드 전체에는 도입하지 않습니다.
5. **프리팹 오버라이드 단위**: Scene Graph는 컴포넌트 단위로 오버라이드합니다.
   Plana M12 프리팹은 이미 계획대로 필드 단위가 더 세밀하고, 변경 세트 저장과도 맞습니다.

## 참고(UE5 공개 문서)
- [Mass Entity 개요](https://dev.epicgames.com/documentation/unreal-engine/overview-of-mass-entity-in-unreal-engine)
- [UMassObserverProcessor API](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/MassEntity/UMassObserverProcessor)
- [FMassExecutionRequirements API](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/MassEntity/FMassExecutionRequirements)
