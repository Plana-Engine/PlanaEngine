# 언리얼 엔진 vs PlanaEngine ECS 구조 비교

> 작성: 2026-12-02. 분석 문서이며 설계 결정이 아닙니다. 결정은 [ARCHITECTURE.md](ARCHITECTURE.md)·[ROADMAP.md](ROADMAP.md)가 원본입니다.
> 언리얼 쪽은 UE5 공개 문서 기준이고, UE6는 Epic 1차 출처로 확인된 내용만 "확인", 나머지는 "미확인"으로 표시합니다.

## 1. 세 모델 한눈에 보기

| 구분 | UE Actor / UActorComponent | UE Mass Entity | PlanaEngine `plana::world` |
| --- | --- | --- | --- |
| 단위 | `AActor`(UObject) + 컴포넌트 객체 | 정수 핸들 엔티티 + Fragment 구조체 | 세대형 `EntityId` + `Uuid` + 값 타입 컴포넌트 |
| 저장 방식 | 객체마다 힙 할당, 가상 함수 | Archetype(컴포넌트 조합)별 Chunk에 SoA로 묶음 | 타입별 Paged Sparse-Set(`ComponentPool`, 촘촘한 배열) |
| 로직 위치 | 객체의 `Tick()`·이벤트(상태+로직 한 몸) | `UMassProcessor`(쿼리 단위 일괄 처리) | `SystemDesc` 시스템(이름·단계·After/Before) |
| 순서 | Tick Group(PrePhysics…PostUpdateWork) + 틱 선행 조건 | Processing Phase + `ExecutionOrder`(그룹·Before/After) | 고정 8단계 + 단계 안 After/Before |
| 병렬 | 대부분 게임 스레드, 일부 컴포넌트만 워커 틱 | 쿼리 읽기/쓰기 요구사항으로 의존 그래프 자동 생성 → 병렬 실행 가능 | `Reads`/`Writes` 선언은 있으나 아직 순차 실행(예약 필드) |
| 태그 | Actor Tags(`FName` 배열, 조회용) | `FMassTag`(크기 0, Archetype만 바꿈) | 전용 태그 개념 없음(빈 컴포넌트로 표현 가능) |
| 공유 데이터 | 데이터 에셋/CDO 참조 | Shared / Const Shared Fragment(여러 엔티티가 한 값 공유), Chunk Fragment | 이름 있는 프로필(`ProfileTuningStore`)을 컴포넌트가 이름으로 참조 |
| 구조 변경 | 즉시 | `FMassCommandBuffer`로 지연 후 일괄 반영 | 지연 명령 버퍼(`FlushCommands`, EntityId 순서로 결정적 반영) |
| 반응 훅 | `BeginPlay`/`EndPlay`, 델리게이트 | Observer Processor(Fragment/Tag 추가·제거 시 일괄 실행) | 풀별 `OnConstruct`/`OnRemove`, 엔티티 생성/파괴 구독(즉시 콜백) |
| 저작 | 에디터 배치, Blueprint, Details 패널 | Entity Config 에셋의 Trait 묶음, Spawner | 에이전트(MCP)가 `.scene.json` 편집, DevTools 미세 조정 |
| 저장 | UPROPERTY 태그 직렬화, CDO/아키타입 대비 차이만 저장, OFPA | 기본 씬 저장 경로 없음(런타임 스폰 중심) | 필드 플래그(`Serializable` 등) 기반 JSON, 트랜잭션 패치, 필드 단위 Patch-Back(M9) |

## 2. 영역별 비교

### 2.1 저장·순회 성능
- **Actor**: 객체가 힙에 흩어져 있고 `Tick()`이 가상 호출이라 수천 개 이상에서 캐시 미스와 틱 오버헤드가 큽니다. Epic도 군중·교통처럼 수가 많은 대상은 Mass로 옮겼습니다(City Sample).
- **Mass**: 같은 조합의 엔티티가 Chunk에 연속으로 있어 쿼리가 Chunk 단위로 배열을 그대로 훑습니다. 대신 컴포넌트/태그 추가·제거는 엔티티를 다른 Archetype으로 옮기는 비용이 들어 명령 버퍼로 모아 처리합니다.
- **Plana**: 한 타입만 도는 순회는 Mass와 비슷하게 빠릅니다. 여러 타입 조합 순회(`World::EachDeterministic`)는 매 호출 후보 벡터 할당, EntityId 정렬, 엔티티마다 다른 풀 조회를 해서 Mass보다 불리합니다. 반대로 런타임 컴포넌트를 자주 붙였다 떼는 경우(진행 중인 숨은 상태 → 컴포넌트 이전)는 Sparse-Set이 유리합니다.
- **판단**: 이미 정한 대로 Sparse-Set 유지가 맞습니다. 병목은 저장 방식이 아니라 조합 쿼리 구현이므로, 그 부분만 고치면 Mass와의 차이 대부분이 사라집니다.

### 2.2 스케줄링·병렬화
- **Actor**: Tick Group과 선행 조건으로 순서를 정하지만, 대부분 게임 스레드에서 돕니다. 순서가 객체 간 숨은 의존으로 퍼지기 쉽습니다.
- **Mass**: 프로세서가 쿼리로 어떤 Fragment를 읽고 쓰는지 선언하면, 엔진이 그 정보로 의존 그래프를 만들고 충돌 없는 프로세서를 병렬로 돌립니다. 접근 선언이 곧 코드의 쿼리이므로 선언과 실제가 어긋나기 어렵습니다.
- **Plana**: 8단계 + After/Before 구조는 Mass의 Phase + ExecutionOrder와 거의 같은 모양이고, 순서가 명시적이고 결정적이라는 점은 더 엄격합니다. 차이는 `Reads`/`Writes`가 사람이 적는 문자열이라 실제 접근과 어긋나도 아무도 모른다는 점입니다.
- **판단**: 병렬 실행을 켜기 전에, 선언과 실제 접근이 맞는지부터 검사해야 합니다(아래 3장 2번).

### 2.3 게임플레이 작성 편의
- **Actor**: 플레이어, 문, 차량처럼 하나뿐인 객체는 상태와 로직이 한 클래스에 있어 사람이 이해하기 쉽습니다. 대신 상속 계층과 숨은 상태가 쌓입니다.
- **Mass**: 대량 처리에는 강하지만 Fragment·Trait·Processor·Observer로 로직이 흩어져 일회성 게임플레이에는 번거롭습니다. 그래서 UE5에서는 Mass와 Actor를 섞어 쓰고, LOD에 따라 Actor ↔ ISM 표현을 바꿉니다(Mass Representation).
- **Plana**: 엔진과 게임 모두 하나의 실행 모델(시스템)만 쓰고 상속은 인터페이스만 허용해서, Actor 쪽의 숨은 상태 문제가 구조적으로 막혀 있습니다. 코드는 AI가 작성하므로 "로직이 여러 파일에 흩어진다"는 Mass의 단점은 사람만큼 크지 않고, 오히려 `Inspect()`로 시스템·컴포넌트를 한 번에 볼 수 있다는 점이 AI에게 유리합니다.

### 2.4 직렬화
- **Actor**: UPROPERTY 리플렉션 + 아키타입(CDO·Blueprint 기본값) 대비 바뀐 값만 저장하는 방식이 핵심입니다. World Partition에서는 Actor 하나당 파일 하나(OFPA)로 병합 충돌을 줄입니다.
- **Mass**: 레벨 저장·로드 경로가 사실상 없고, Spawner와 Config 에셋에서 런타임에 만들어 냅니다. 저장 게임은 프로젝트가 직접 구현해야 합니다.
- **Plana**: 이 영역은 Plana가 가장 앞서 있습니다. `Uuid` 기반 참조, 필드 플래그로 저장/검사/튜닝 대상 분리, 선검증 후 원자적 적용, 롤백, 에이전트 JSON 패치가 모두 같은 리플렉션 위에 있습니다. M9의 "저장 안 된 변경 → 필드 단위 저장"은 UE의 "아키타입 대비 차이만 저장"과 같은 방향입니다.

### 2.5 도구
- **Actor**: Details 패널, 아웃라이너, Blueprint 디버거, Live Coding까지 사람이 쓰는 도구가 가장 풍부합니다.
- **Mass**: Mass Debugger 창, Gameplay Debugger 카테고리, 콘솔 명령 정도로, Actor보다 들여다보기가 어렵습니다.
- **Plana**: 사람용 저작 UI는 만들지 않기로 했고(DevTools는 디버그 도구), 대신 `Inspect()` JSON, MCP 명령, `sim.step observe`처럼 에이전트가 읽고 조작하는 도구가 1급입니다. 목표가 다르므로 UE 수준의 에디터를 따라갈 필요는 없습니다.

## 3. Plana에 가져올 점

1. **조합 쿼리 개선(M9 초 ECS 벤치마크 직후, 이미 제안된 항목)**: 쿼리 결과 캐시, 가장 작은 풀을 기준으로 순회, 매 호출 할당·정렬 제거, 자주 쓰는 조합은 EnTT식 그룹. Archetype 전환은 벤치마크가 계속 나쁠 때만 검토합니다.
2. **`Reads`/`Writes` 자동 검사(병렬 실행보다 먼저)**: Mass는 쿼리가 곧 접근 선언입니다. Plana는 디버그 빌드에서 시스템 실행 중 실제로 건드린 풀을 기록해 선언과 비교하고, 어긋나면 CI에서 실패시키면 됩니다. 이게 맞아야 나중에 같은 단계 안 시스템을 안전하게 병렬로 돌릴 수 있습니다.
3. **청크 단위 병렬 순회**: Mass처럼 한 시스템 안에서 엔티티를 덩어리로 나눠 `JobSystem`에 넘기는 `ParallelEach` 계열을 추가합니다. 결정성은 "덩어리 안 처리는 독립, 결과 반영은 EntityId 순서"로 지킵니다. M14·M15 대량 엔티티 전에 필요합니다.
4. **공유 데이터 = 프로필**: Mass의 Const Shared Fragment는 Plana의 `ProfileTuningStore` 프로필 참조와 같은 개념입니다. 새 도메인도 "엔티티마다 복사" 대신 프로필 이름 참조를 기본으로 유지합니다.
5. **관찰자(Observer)를 지연·일괄 방식으로**: 지금의 `OnConstruct`/`OnRemove`는 즉시 콜백이라 순서가 구조 변경 위치에 따라 달라질 수 있습니다. Mass처럼 명령 버퍼 반영 직후 한 번에 실행하고, 그 목록을 `Inspect()`에 노출하는 방향을 검토합니다.
6. **프리팹 = Trait 묶음 + 차이 저장(M9 프리팹 설계 때)**: Mass Entity Config의 Trait 묶음과 UE의 아키타입 대비 차이 저장을 합친 형태가 Plana의 프리팹(컴포넌트 JSON 묶음 + 인스턴스 오버라이드)과 잘 맞습니다. 인스턴스는 프리팹과 다른 필드만 저장합니다.
7. **처리 LOD(M15 살아있는 오픈월드)**: Mass LOD처럼 먼 NPC·차량은 업데이트 빈도를 낮추고 표현을 단순화하는 "처리 LOD" 컴포넌트와 시스템을 둡니다. 저장 방식 변경 없이 순회 대상만 줄입니다.
8. **태그는 빈 컴포넌트로 충분**: Sparse-Set에서는 태그도 풀 하나라 Mass처럼 Archetype 이동 비용이 없습니다. 별도 태그 개념은 만들지 않습니다.

## 4. UE6 관련 사실 확인

Epic 1차 출처: [The Road to Unreal Engine 6](https://www.unrealengine.com/news/the-road-to-ue-6) (Marcus Wassmer).

**확인됨(Epic 블로그 원문)**
- UE6에는 Verse 위에 새로 만든 게임플레이 프레임워크 "Scene Graph"가 들어갑니다.
- "Actors and Blueprints will be in early versions of UE6"이며, 새 프레임워크가 충분히 성숙하면 deprecated 될 예정입니다.
- Verse 함수는 원자적 트랜잭션으로 실행되어 롤백·재시뮬레이션할 수 있고, Verse에서 부르는 C++도 트랜잭션 의미가 적용됩니다. 현재 Verse는 단일 스레드로 돌며, 트랜잭션을 여러 스레드에서 자동 병렬 실행하는 것은 앞으로 할 일이라고 밝혔습니다.
- Early Access는 2027년 말 목표, 정식 출시는 그 뒤 12~18개월입니다.

**UEFN 문서로 확인되는 것**: 현재 UEFN의 Scene Graph는 엔티티·컴포넌트·프리팹으로 구성됩니다([Scene Graph in UEFN](https://dev.epicgames.com/documentation/en-us/uefn/scene-graph-in-unreal-editor-for-fortnite), [Prefabs](https://dev.epicgames.com/documentation/uefn/prefabs-and-prefab-instances-in-unreal-editor-for-fortnite)).

**미확인**
- 2026년 11월 보도(Unreal Fest Tokyo 기조연설, GamesIndustry.biz 인용)의 "UE6 Early Access부터 Blueprint와 Actor 게임플레이 프레임워크 제외": Epic 원문을 확인하지 못했습니다. 6월 블로그의 "초기 버전에는 포함"과 다릅니다.
- Scene Graph의 내부 저장 방식(Archetype인지 등)과 Mass Entity와의 관계: Epic 1차 출처에서 언급을 찾지 못했습니다. "UE6 = ECS"라는 표현은 일부 매체의 해석입니다.

**Plana에 주는 시사점**: 확인된 범위에서 UE6의 방향(상속형 Actor에서 엔티티·컴포넌트 조합으로, 트랜잭션·롤백 가능한 게임플레이 상태)은 Plana가 이미 택한 방향(값 타입 컴포넌트, 숨은 상태를 컴포넌트로 이전, 트랜잭션 패치·롤백)과 같습니다. 방향을 바꿀 이유는 없고, Plana의 과제는 2장 성능·병렬 부분입니다.

## 참고(UE5 공개 문서)
- [Mass Entity 개요](https://dev.epicgames.com/documentation/unreal-engine/overview-of-mass-entity-in-unreal-engine)
- [UMassObserverProcessor API](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/MassEntity/UMassObserverProcessor)
- [FMassExecutionRequirements API](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/MassEntity/FMassExecutionRequirements)
