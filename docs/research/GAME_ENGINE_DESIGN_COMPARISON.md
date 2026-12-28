# 게임 엔진 설계 비교 분석 (Unreal 외)

> 기준: PlanaEngine `main` e128321(C++로 만들던 때).
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> Unreal Actor/Mass/UE6는 [UNREAL_ECS_COMPARISON.md](UNREAL_ECS_COMPARISON.md)에서 다루므로 여기서는 반복하지 않습니다.
> Unity Entities(DOTS)의 메모리 레이아웃·커맨드 버퍼·잡 의존성·변경 필터·Baking·프리팹 심층 비교는 [UNITY_ECS_COMPARISON.md](UNITY_ECS_COMPARISON.md)에 있습니다.
> Bevy 0.20의 저장·스케줄·변경 감지·필요 컴포넌트·훅/옵저버·관계·BSN 씬·렌더 구조 심층 비교는 [BEVY_ECS_COMPARISON.md](BEVY_ECS_COMPARISON.md)에 있습니다(아래 5장의 Bevy BSN 미확인 항목을 채움).

## 0. 범위와 출처 표기

**대상 엔진**: Unity(GameObject, DOTS/Entities), Godot 4, Bevy, Flecs(라이브러리와 그 위에 만든 엔진), O3DE, Stride, Source 2, 그리고 공개 발표가 있는 사내 엔진(Frostbite, Decima, id Tech, Naughty Dog, Bungie Destiny).

**비교 축**: 객체 모델 · 스케줄링/스레딩 · 렌더링 구조 · 에셋 파이프라인/VFS · 스크립팅/핫 리로드 · 에디터/도구 · 직렬화/프리팹 · 물리 통합.

**출처 표기** (각 주장 끝에 붙임)
- **[확인]**: 공식 문서·공식 블로그·공개 발표 자료가 있고, 이번 작성 때 해당 자료의 존재와 요지를 확인했습니다.
  링크는 끝의 참고 목록에 있습니다.
- **[요약]**: 공개 자료에 근거하지만 이번에 원문을 다시 읽지 않은 세부입니다.
  버전에 따라 달라졌을 수 있습니다.
- **[미확인]**: 비공개 엔진의 내부, 역공학 결과, 보도·커뮤니티 발언에 근거한 내용입니다.
  설계 판단의 근거로 쓰기 전에 확인이 필요합니다.

---

## 1. 한눈에 보기

### 1.1 객체 모델·실행 모델

| 엔진 | 게임 객체 단위 | 저장 방식 | 로직 위치 | 계층 구조 |
| --- | --- | --- | --- | --- |
| Unity GameObject | `GameObject` + `MonoBehaviour` 컴포넌트(관리 객체) | 객체별 힙 할당 | 컴포넌트의 `Update()` 등 콜백 | `Transform` 부모/자식 |
| Unity DOTS | `Entity` 정수 핸들 + `IComponentData` 구조체 | Archetype별 16KB Chunk [확인] | `ISystem`/`SystemBase`, `SystemGroup` | `Parent`/`Child` 컴포넌트 |
| Godot 4 | `Node`(상속 계층) + 씬 트리 | 노드 객체, 실제 데이터는 Server 쪽 `RID` [확인] | 노드 스크립트 `_process`/`_physics_process`, 시그널 | 씬 트리 자체 |
| Bevy | `Entity` + Rust 구조체 컴포넌트 | 기본 Archetype Table, 컴포넌트별 `SparseSet` 선택 가능 [확인] | 시스템 함수(파라미터가 곧 접근 선언) | `ChildOf`/`Children` 관계 [요약] |
| Flecs | `ecs_entity_t` (컴포넌트·시스템·관계도 엔티티) | Archetype Table | 시스템(=쿼리 + 콜백), 옵저버 | `ChildOf` 관계(Pair) [요약] |
| O3DE | `AZ::Entity` + `AZ::Component`(객체) | 객체별 할당 | 컴포넌트 + EBus 메시지 | Transform 컴포넌트 부모 |
| Stride | `Entity` + `EntityComponent`(객체) | 객체 + `EntityProcessor`가 컴포넌트를 모아 처리 [요약] | 스크립트(`SyncScript` 등)와 프로세서 | `TransformComponent` 부모 |
| Source 2 | 서버/클라 엔티티 클래스(C++ 상속) | 객체, 스키마로 필드 메타데이터 [미확인] | 엔티티 `Think`, 입출력 이벤트(I/O) [요약] | 엔티티 부모 연결 |
| **Plana** | 세대형 `EntityId` + `Uuid` + 값 타입 컴포넌트 | 타입별 Paged Sparse-Set | `SystemDescription` 시스템, 고정 8단계 | `TransformComponent::ParentUuid` |

### 1.2 런타임 서비스

| 엔진 | 스케줄링 | 렌더링 구조 | 에셋/VFS | 스크립팅·핫 리로드 | 물리 |
| --- | --- | --- | --- | --- | --- |
| Unity | GO: 메인 스레드 콜백 / DOTS: 그룹 + 잡 의존성 자동 추적 [확인] | SRP(URP/HDRP), Unity 6 URP Render Graph [확인] | `.meta` GUID, `Library` 임포트 캐시, Addressables [요약] | C#, 도메인 리로드 | PhysX(GO), Unity Physics/Havok(DOTS) |
| Godot | 메인 스레드 씬 트리, Server는 별도 스레드 가능 [요약] | `RenderingDevice`(Vulkan/D3D12/Metal), Forward+/Mobile/Compatibility [요약] | `res://`·`user://`, `.import` + `.godot/imported`, `.pck` [요약] | GDScript 저장 시 리로드, C#, GDExtension | 자체 GodotPhysics, 4.4부터 Jolt 내장 [확인] |
| Bevy | Schedule + 접근 기반 자동 병렬 실행, 모호성 검출 [확인] | 별도 Render World + `ExtractSchedule`, 파이프라인 렌더링 [확인] | `AssetServer`, 에셋 소스(`name://`), 0.12 Asset Processor + `.meta` [확인] | 없음(Rust), 핫패칭 실험 [미확인] | 서드파티(Avian, Rapier) |
| Flecs | Pipeline 단계 + 동기화 지점 자동 삽입, 워커 스레드 [요약] | 엔진 쪽 몫(라이브러리) | 엔진 쪽 몫 | Flecs Script(텍스트 씬/프리팹) 리로드 [요약] | 엔진 쪽 몫 |
| O3DE | Job/Task Graph, EBus | Atom: RHI + RPI, JSON Pass Template [확인] | Asset Processor(소스→제품, 빌더), 별칭 경로, `.pak` [요약] | Lua, Script Canvas | PhysX Gem |
| Stride | 프로세서 순서 + 스크립트 스케줄러(async) [요약] | Graphics Compositor, Render Feature, SDSL 셰이더 믹스인 [요약] | 에셋 컴파일러 + 오브젝트 DB, URL 기반 콘텐츠 [요약] | C#(.NET 8), 에디터에서 스크립트 리로드 [요약] | Bullet → 4.2부터 Bepu [확인] |
| Source 2 | [미확인] | [미확인] | 텍스트 소스(KV3 등) → `resourcecompiler` → `_c`, VPK [확인/요약] | VScript, s&box는 C# 핫 리로드 [요약] | Rubikon(사내) [요약] |
| Frostbite | 잡 그래프 [요약] | FrameGraph [확인] | 데이터베이스형 파이프라인 [미확인] | Schematics(비주얼) [미확인] | [미확인] |
| **Plana** | 고정 8단계 + After/Before, 순차 실행, `Reads`/`Writes` 검사(#64) | RenderGraph(서브리소스 배리어), RenderScene 추출, Clustered Forward+ | `engine://`·`game://` VFS, Cooker → `.passet`, `.pak`은 배포 패키징 때 | 스크립트 없음, C++ `IGameModule` + JSON `Tuning`/Hot Reload | Jolt(배정밀도) |

---

## 2. 축별 비교

### 2.1 객체 모델

**세 가지 계열**
1. **상속형 객체 + 컴포넌트 객체**: Unity GameObject, O3DE, Stride, Source 2. 사람이 이해하기 쉽고 에디터와 잘 맞지만, 객체가 흩어지고 상태가 콜백 곳곳에 숨습니다.
2. **노드 트리**: Godot.
   노드 하나가 하나의 역할(스프라이트, 충돌체, 타이머)이고, 조합은 자식 노드를 붙여서 합니다.
   Godot 개발진은 "ECS가 아닌 이유" 글에서 노드는 고수준 편의 계층이고, 성능이 필요한 부분은 그 아래 Server(렌더링·물리)가 데이터 지향으로 처리한다고 설명합니다 [확인].
   즉 "사람용 객체 + 내부 데이터 지향 서버"의 2층 구조입니다.
3. **순수 ECS**: Unity DOTS, Bevy, Flecs.
   Unity DOTS와 Flecs는 Archetype만, Bevy는 Archetype이 기본이고 컴포넌트별로 Sparse-Set 저장을 고를 수 있습니다 [확인].
   Flecs는 관계(Pair, `ChildOf`, `IsA`)를 1급으로 두어 계층·프리팹 상속까지 같은 쿼리로 다룹니다 [요약].

**Plana의 위치**: 3번 계열이지만 Sparse-Set 전용이고, Godot의 "Server"에 해당하는 것을 **비공개 서브시스템 테이블**(`JPH::BodyID`, GPU 캐시 등을 `EntityId`로 키잉)로 두고 있습니다.
이것은 Godot의 `RID` 구조와 같은 발상이라 검증된 방향입니다.
다른 점은 Plana가 "잃어도 결과가 안 바뀌는 캐시만 테이블에, 다음 틱이 읽는 상태는 컴포넌트에"라는 규칙(AGENTS.md 9)을 강제한다는 점이며, Godot은 이런 규칙이 없어 상태가 Server와 노드에 나뉘어 저장되기 쉽습니다.

**판단**: Bevy의 "기본 Archetype + 선택적 Sparse-Set"은 Plana가 나중에 조합 쿼리 성능이 정말 문제될 때 갈 수 있는 길을 보여 줍니다.
즉 "전부 Archetype으로 이전"이 아니라 "자주 같이 도는 소수 컴포넌트만 묶음 저장"이라는 중간 단계가 있습니다.
지금 저장 방식을 바꿀 이유는 없습니다(Unreal 비교 문서 3장 1번과 같은 결론).

### 2.2 스케줄링과 스레딩

**공개된 방식들**
- **Unity DOTS**: 시스템은 `InitializationSystemGroup`/`SimulationSystemGroup`/`PresentationSystemGroup` 안에서 `UpdateBefore`/`UpdateAfter`로 정렬됩니다.
  잡을 예약할 때 시스템이 접근하는 컴포넌트 타입을 기준으로 `JobHandle` 의존성이 자동으로 연결되고, 잡 안전 시스템이 같은 데이터를 쓰는 두 잡을 실행 시점에 잡아냅니다 [확인].
- **Bevy**: 시스템 함수의 파라미터(`Query<&mut T>`, `Res<R>`)가 곧 읽기/쓰기 선언이라 선언과 실제가 어긋날 수 없습니다.
  멀티스레드 실행기는 이 정보로 충돌 없는 시스템을 병렬 실행하고, 순서가 정해지지 않은 채 같은 데이터를 건드리는 시스템 쌍은 "모호성(ambiguity)"으로 보고할 수 있습니다 [확인].
  `Commands`(구조 변경)는 지연되었다가 동기화 지점에서 반영됩니다 [요약].
- **Flecs**: 기본 파이프라인 단계(`OnLoad` → `PostLoad` → `PreUpdate` → `OnUpdate` → `OnValidate` → `PostUpdate` → `PreStore` → `OnStore`)가 있고, 시스템이 지연 명령으로 무엇을 쓰는지 보고 동기화 지점을 자동으로 넣습니다 [요약].
- **Naughty Dog**: 파이버 기반 잡 시스템으로 엔진 전체를 잡으로 쪼개고, 게임 로직 N 프레임 · 렌더 N-1 · GPU N-2를 겹쳐 실행했습니다(*Parallelizing the Naughty Dog Engine Using Fibers*, GDC 2015) [확인].
- **Bungie Destiny**: 게임 시뮬레이션과 렌더러를 "추출(extract) → 준비(prepare) → 제출(submit)" 단계로 분리해, 렌더 쪽은 게임 상태의 읽기 전용 사본만 보게 했습니다(GDC 2015 Tatarchuk·Genova 발표) [확인/요약].
- **id Tech 7**: 메인 스레드 없이 모든 작업을 잡으로 돌린다는 개발자 발언이 알려져 있습니다 [미확인].

**Plana의 위치**: 고정 8단계(`Input` … `Render`) + 단계 안 After/Before는 Unity의 SystemGroup, Flecs의 파이프라인 단계와 같은 모양입니다.
`RenderSync`에서 `RenderScene` 스냅샷을 만드는 구조는 Destiny의 extract 단계, Bevy의 `ExtractSchedule`과 같습니다.
`Reads`/`Writes`는 아직 문자열 선언이지만, #64로 디버그 실행 시 실제 접근과 비교하는 검사가 들어갔습니다.

**판단**:
- 다음 단계는 Bevy식 **모호성 검사**입니다.
  같은 단계 안에서 순서가 정해지지 않았고 한쪽이 쓰는 컴포넌트를 다른 쪽이 읽거나 쓰는 시스템 쌍을 CI에서 보고하면, 병렬 실행을 켜기 전에 결정성 위험을 미리 찾을 수 있습니다.
  Plana는 결정성이 원칙이므로 "모호하면 실패"가 기본값이어야 합니다.
- Naughty Dog/Destiny/Bevy 모두 **시뮬레이션 N+1과 렌더 N을 겹치는** 파이프라이닝을 씁니다.
  Plana는 이미 추출 경계를 갖췄으므로 오픈월드 스트리밍 전에 켤 수 있는 위치에 있습니다.
  단, 겹치면 입력→화면 지연이 한 프레임 늘어나므로 Stage 2·3 샘플에서 측정하고 켜는 것이 맞습니다.

### 2.3 렌더링 구조

- **Frostbite FrameGraph**(GDC 2017): 프레임마다 패스와 리소스를 선언하는 그래프를 만들고, 쓰이지 않는 패스 제거, 일시 리소스의 메모리 앨리어싱, 비동기 컴퓨트 배치를 자동으로 합니다.
  이후 거의 모든 엔진의 render graph가 이 발표를 참고했습니다 [확인].
- **Unity**: SRP로 렌더 파이프라인 자체를 C#으로 교체할 수 있게 했고, Unity 6부터 URP가 Render Graph를 기본으로 씁니다(패스 컬링, 리소스 수명 관리, Render Graph Viewer) [확인].
- **O3DE Atom**: RHI(DX12/Vulkan/Metal) 위에 RPI를 두고, 렌더 파이프라인을 JSON **Pass Template**으로 데이터화했습니다.
  패스 연결을 코드 수정 없이 파일로 바꿀 수 있습니다 [확인].
- **Godot 4**: `RenderingDevice`가 Vulkan·D3D12·Metal을 감싸는 저수준 계층이고, 그 위에 Forward+(클러스터드), Mobile, Compatibility(OpenGL) 렌더러를 둡니다. 4.3에서 `RenderingDevice` 안에 명령 그래프를 넣어 배리어와 순서를 자동화했습니다 [요약].
- **Bevy**: 별도 Render World로 추출한 뒤 렌더 그래프를 실행합니다. wgpu를 써서 백엔드를 추상화합니다 [확인/요약].
- **Stride**: 셰이더를 SDSL 믹스인으로 조합하고, Render Feature 단위로 확장합니다 [요약].
  Slang 모듈/인터페이스로 머티리얼을 조합하려는 Plana와 가장 비슷한 발상입니다.
- **id Tech 6/7**: Clustered Forward 렌더링에 거의 모든 것을 맞추고, 디퍼드를 쓰지 않으면서 데칼·머티리얼 다양성을 확보했습니다(SIGGRAPH 2016, 2020) [확인]. id Tech 8(Doom: The Dark Ages)은 레이 트레이싱을 필수로 했습니다(SIGGRAPH 2025 발표) [확인/요약].
- **Decima**: Horizon Zero Dawn에서 GPU 기반 절차적 배치(GDC 2017)와 조명·AA 개선(SIGGRAPH 2017)을 발표했습니다 [확인].

**Plana의 위치**: 단일 Vulkan 1.3 백엔드 + 서브리소스 단위 의존 추적 RenderGraph + Clustered Forward+는 id Tech 쪽 선택과 같은 방향이며, 멀티 백엔드를 포기한 대신 RHI가 얇습니다.
Frostbite FrameGraph 대비 아직 없는 것은 **일시 리소스 메모리 앨리어싱**과 **비동기 컴퓨트 큐 배치**입니다(`engine/render`·`engine/rhi` 코드 검색 기준).

**판단**:
- 앨리어싱은 해상도와 효과 수가 늘어나는 대기·시간대 작업에서 VRAM 여유를 만드는 가장 싼 수단입니다.
  RenderGraph가 이미 수명을 알고 있으므로 추가 비용이 작습니다.
- O3DE의 JSON Pass Template은 Plana의 "선언적 JSON" 원칙과 잘 맞지만, 패스 연결을 데이터로 열면 검증 범위가 넓어집니다.
  Plana에는 **패스 구성 전체가 아니라 "어떤 패스를 켜고 어떤 순서로 둘지" 정도만 JSON**(지금의 `PostProcessProfile` 방식)으로 두는 편이 맞습니다.
  에이전트가 패스를 바꿨을 때 골든 이미지로 검증하는 흐름은 이미 있습니다.
- Unity Render Graph Viewer처럼 그래프를 볼 수 있어야 디버깅이 됩니다.
  Plana에서는 `render` 서브시스템 `Inspect()`에 패스·리소스·배리어 목록을 JSON으로 내보내면 에이전트용 뷰어가 됩니다.

### 2.4 에셋 파이프라인과 VFS

- **Unity**: 모든 에셋 옆에 `.meta` 파일(GUID + 임포트 설정)을 두고, 임포트 결과는 `Library/`에 캐시합니다.
  참조는 경로가 아니라 GUID라서 파일을 옮겨도 깨지지 않습니다 [요약].
- **Godot**: `res://`(프로젝트), `user://`(쓰기 가능 사용자 데이터) 두 루트가 있고, 소스 옆 `.import` 파일에 설정과 결과 경로를, `.godot/imported/`에 결과를 둡니다.
  배포 시 `.pck`로 묶습니다 [요약].
- **Bevy**: 에셋 소스를 이름으로 등록해 `name://path`로 읽고(`embedded://` 포함), 0.12부터 Asset Processor가 소스를 미리 가공해 `.meta`에 처리 방식을 기록합니다 [확인].
- **O3DE**: 별도 프로세스인 Asset Processor가 소스 폴더를 감시하며 "빌더"로 제품 에셋을 만들고, 에셋은 소스 UUID + 하위 ID로 식별합니다.
  경로 별칭(`@products@` 등)을 씁니다 [요약].
- **Source 2**: 사람이 다루는 소스(`.vmdl`, `.vmat` 등 KeyValues3 텍스트)를 `resourcecompiler`가 `_c` 바이너리로 컴파일하고, 배포는 VPK입니다 [확인/요약].
- **Decima**: Horizon 개발 때 기존 DCC 플러그인 중심 도구를 엔진 코드를 공유하는 자체 에디터로 다시 만든 과정을 발표했습니다(*Creating a Tools Pipeline for Horizon: Zero Dawn*, GDC 2017) [확인].
  세부 데이터 형식은 [미확인].

**Plana의 위치**: `engine://`/`game://` 접두사 강제, 샌드박스, 원자적 저장은 Godot `res://`·Bevy 에셋 소스와 같은 설계이며 접두사 누락을 CTest로 막는 점은 더 엄격합니다.
Cooker가 `.passet`과 `asset_manifest.json`을 만드는 것은 Source 2의 소스→`_c`와 같습니다.
씬은 에셋을 파일 경로가 아니라 쿠킹 키(`pbr_test_kit/mesh_0`, 쿠커 `--prefix` 기준)로 참조하므로, 소스 파일을 옮겨도 접두어가 같으면 참조가 유지됩니다.
ARCHITECTURE 1장 원칙(에셋의 안정적 ID)과 Editor 완료 조건(다시 쿠킹해도 씬 불변)이 이미 이 문제를 다룹니다.

**판단**:
- **에셋 ID**: Unity `.meta` GUID와 같은 역할은 Plana에서 쿠킹 키가 이미 맡고 있습니다(위 참고).
  남는 위험은 glTF 안의 메시·머티리얼 순서가 바뀔 때 `mesh_N` 번호가 달라지는 것이며, 이는 Editor 완료 조건의 재쿠킹 회귀 테스트가 다룹니다.
  별도 Uuid 사이드카는 필요하지 않습니다.
- **쿠킹을 증분·의존성 기반으로**: O3DE·Bevy·Unity 모두 "소스 해시 + 설정 해시 + 쿠커 버전"이 같으면 다시 만들지 않습니다.
  Plana의 Cooker가 결정적이라는 점을 살려, 이 해시를 매니페스트에 기록하면 캐시 재사용과 "왜 다시 쿠킹됐나"를 에이전트가 설명할 수 있습니다.
- **쿠킹을 런타임과 분리된 프로세스로 유지**: O3DE의 Asset Processor처럼 감시·쿠킹을 별도 프로세스로 두면 에디터/런타임 크래시와 분리됩니다.
  Plana는 이미 `plana_cooker`가 별도 실행 파일이므로 "감시 모드"만 추가하면 됩니다.

### 2.5 스크립팅과 핫 리로드

- **Unity**: C# 전체를 다시 컴파일하고 도메인을 다시 로드합니다.
  프로젝트가 커지면 반복 시간이 길어지는 것이 가장 큰 불만이며, CoreCLR 전환을 로드맵에 올렸습니다 [확인/요약].
- **Godot**: GDScript는 저장 즉시 실행 중인 게임에 다시 로드되고, 네이티브 확장은 GDExtension으로 붙입니다 [요약].
- **Bevy**: 스크립트 언어가 없고 Rust 재컴파일이 기본입니다.
  실험적 핫패칭이 논의·도입되었다는 보도가 있으나 범위는 [미확인].
- **O3DE**: Lua와 노드형 Script Canvas [요약].
  **Stride**: C# 스크립트를 에디터에서 다시 로드 [요약].
  **Source 2**: VScript, s&box는 C# 핫 리로드 [요약].
  **Frostbite**: Schematics 비주얼 스크립팅 [미확인].

**Plana의 위치**: 스크립트 VM을 두지 않고, C++ `IGameModule` + JSON `Tuning` + 파일 Hot Reload + 스냅샷 Fast Restart로 반복 속도를 확보합니다.
다른 엔진들의 경험으로 보면 이 선택의 약점은 "로직 변경 = C++ 재빌드"이고, 강점은 언어 경계가 없어 에이전트가 한 언어로 디버깅한다는 점입니다.

**판단**:
- 사람이 쓰는 엔진은 반복 속도 때문에 스크립트를 두지만, Plana에서 코드를 쓰는 주체는 에이전트입니다.
  에이전트에게 비싼 것은 재빌드 시간보다 **잘못된 상태를 다시 재현하는 시간**이므로, 스크립트 VM 대신 지금처럼 **스냅샷 → 수정 → 같은 입력으로 재실행**을 강화하는 편이 맞습니다.
- 다만 `games/*` 모듈 재빌드 시간이 문제가 되면(Stage 2에서 측정), 엔진을 재시작하지 않고 게임 모듈만 교체하는 DLL 리로드보다 **"월드 스냅샷 저장 → 프로세스 재시작 → 스냅샷 복원"** 이 결정성과 ABI 문제 모두에서 안전합니다.
  이미 있는 Fast Restart의 시간을 Stage 2 게이트로 측정해 두는 것을 권합니다.

### 2.6 에디터와 도구

- **사람 중심 에디터**: Unity, Godot(에디터가 엔진으로 만든 앱), O3DE(Qt), Stride(Game Studio), Source 2(Hammer).
  모두 에디터가 곧 저작 수단입니다.
- **원격 관찰 도구**: **Flecs Explorer**는 실행 중인 앱의 REST API에 브라우저로 붙어 엔티티·쿼리·시스템 통계를 보여 줍니다 [확인].
  Godot 4.4는 실행 중인 게임 안에서 노드를 선택·편집하는 기능을 추가했습니다 [확인/요약].
  Unity DOTS는 Entities Hierarchy·Systems 창으로 실행 중인 월드를 봅니다 [요약].
- **Decima**: 게임 런타임 코드를 에디터와 공유해, 에디터에서 보는 것이 게임과 같게 만든 것이 핵심이라고 발표했습니다 [확인/요약].

**Plana의 위치**: Plana는 의도적으로 저작 UI를 두지 않고(Editor는 디버그 도구), 에이전트용 MCP·`Inspect()`를 1급으로 둡니다.
공개 엔진 중 이것과 가장 가까운 것은 Flecs의 REST API + Explorer입니다.
차이는 Flecs가 "보기·쿼리"에 집중하는 반면 Plana는 쓰기(패치, 스폰, 저장)와 시뮬레이션 제어(`sim_step`)까지 같은 채널로 연다는 점입니다.

**판단**:
- Plana의 `world_query`는 이미 컴포넌트 포함/제외, 이름, 태그, UUID로 거를 수 있습니다.
  Flecs 쿼리 언어 대비 빠진 것은 **필드 값 조건**(예: 속도 > 10, 특정 `EntityRef`를 가리키는 엔티티)과 **관계 순회**(이 엔티티의 자식 전체)입니다.
  이 둘을 더하면 에이전트가 수천 엔티티 중 대상을 찾을 때 컴포넌트 값을 통째로 받아 직접 거를 필요가 없어집니다.
- `SystemScheduler::Inspect()`는 이미 시스템별 실행 시간(last/avg/max)과 미선언 접근을 내보냅니다.
  Flecs 통계처럼 **처리한 엔티티 수**를 더하면 "느려진 이유가 엔티티 증가인지 시스템 자체인지"를 에이전트가 바로 구분할 수 있습니다.

### 2.7 직렬화와 프리팹

- **Unity**: 씬·프리팹이 YAML 텍스트이고, 참조는 GUID + fileID입니다.
  중첩 프리팹과 프리팹 변형(Variant)이 있고, 인스턴스는 원본 대비 바뀐 속성만 "수정 목록"으로 저장합니다 [요약].
  DOTS는 저작용 GameObject를 **Baking**해 런타임용 엔티티 씬 바이너리로 바꿉니다.
  저작 데이터와 런타임 데이터를 명확히 나눈 것이 특징입니다 [확인].
- **Godot**: `.tscn` 텍스트 씬이 곧 프리팹이고, 씬을 다른 씬에 인스턴스로 넣거나 상속할 수 있습니다.
  인스턴스는 바뀐 속성만 저장합니다 [요약].
- **O3DE**: 프리팹이 JSON이며, 중첩 프리팹 인스턴스의 오버라이드를 **표준 JSON Patch**로 저장합니다 [확인].
- **Flecs**: 프리팹이 `IsA` 관계로 연결된 엔티티이고, 인스턴스는 프리팹 컴포넌트를 공유하다가 오버라이드할 때만 자기 사본을 가집니다.
  Flecs Script로 텍스트 정의와 리로드를 지원합니다 [요약].
- **Bevy**: 리플렉션 기반 RON 씬(`DynamicScene`)을 써 왔고, 0.19에서 새 씬 형식(BSN, "next-gen scenes")을 도입했습니다 [확인: 릴리스 제목 수준, 세부 미확인].
- **Source 2**: 맵·모델 소스가 KeyValues3 텍스트이고 컴파일 결과만 바이너리입니다 [요약].

**Plana의 위치**: `Uuid` 참조, 필드 플래그로 저장 대상 결정, 트랜잭션 패치, 필드 단위 Patch-Back은 Unity/Godot의 "바뀐 것만 저장"과 같은 방향입니다.
프리팹(`.prefab.json`, 인스턴스 오버라이드, `prefab.apply`)은 프리팹 마일스톤에서 다룹니다.

**판단**:
- **오버라이드 형식은 O3DE처럼 표준을 고르는 편이 낫습니다.**
  RFC 6902 JSON Patch는 경로(`/components/Transform/Position`)가 명확하고 도구가 많지만 배열 인덱스 경로가 불안정합니다.
  Plana의 컴포넌트는 이름으로 묶인 필드라 배열 문제가 적으므로, "엔티티 UUID + 컴포넌트 이름 + 필드 경로 → 값" 형태(사실상 RFC 7386 Merge Patch에 UUID 키를 더한 것)가 "통일 편집 모델"에 이미 정해진 Pending Changes 단위와 같습니다.
  프리팹 오버라이드도 이 단위를 그대로 쓰면 저장·되돌리기·에이전트 diff가 모두 하나로 맞습니다.
- **Flecs의 "공유 후 쓰기 시 복사"는 따라가지 않는 편이 낫습니다.**
  메모리는 아끼지만 "이 값이 어디서 왔나"를 런타임에 추적해야 해서 결정성·`Inspect()`가 복잡해집니다.
  Plana는 스폰 시점에 프리팹 값을 컴포넌트에 펼치고, 공유가 필요한 값은 지금처럼 `ProfileTuningStore` 프로필 참조로 두는 것이 맞습니다.
- **Unity Baking의 교훈은 "저작 형식 ≠ 런타임 형식"을 일찍 나누는 것**입니다.
  Plana는 지금 `.scene.json`을 런타임이 직접 읽습니다.
  오픈월드 스트리밍에서 셀 로드 시간이 문제가 되면, Cooker가 씬도 바이너리 셀로 쿠킹하는 경로를 두되 원본은 계속 JSON으로 유지하면 됩니다.
  배포 패키징의 `.pak`에 이미 청크 단위 읽기가 계획되어 있으므로, 이 판단은 스트리밍 측정 이후로 미뤄도 됩니다.

### 2.8 물리 통합

- **Godot 4.4**: Jolt를 엔진 내장 옵션으로 넣었습니다(Godot Jolt 확장을 모듈로 통합) [확인].
  Godot은 물리 엔진을 `PhysicsServer3D` 뒤에 숨기고 노드는 `RID`만 들고 있습니다 [확인].
- **Stride 4.2**: Bullet 대신 Bepu Physics 통합을 추가했습니다 [확인].
- **Unity**: GameObject는 PhysX, DOTS는 상태를 들고 있지 않는(stateless) Unity Physics 또는 Havok을 선택합니다.
  Unity Physics는 매 스텝 ECS 데이터에서 물리 월드를 다시 만듭니다 [요약].
- **O3DE**: PhysX를 Gem으로 통합합니다 [요약].
  **Source 2**: 사내 Rubikon [요약].
  **Bevy**: 공식 물리가 없고 Avian(ECS 네이티브)과 Rapier 연동이 쓰입니다 [요약].

**Plana의 위치**: Jolt + 배정밀도 + `JPH::BodyID`는 비공개 테이블 + 상태는 컴포넌트(#61)로, Godot의 Server/RID 구조와 같습니다.

**판단**:
- Godot이 Jolt를 넣으면서 겪은 차이(충돌 마진, 소프트 바디·조인트 일부 차이)를 문서에 정리해 두었습니다 [확인: 문서 존재].
  Plana가 래그돌·차량을 확장할 때 참고할 만한 Jolt 실사용 사례입니다.
- Unity Physics의 "상태 없는 물리"는 결정성·롤백에 강하지만 매 스텝 재구축 비용이 큽니다.
  Plana는 멀티플레이 롤백이 필요해질 때만 "Jolt 상태 스냅샷(`SaveState`/`RestoreState`)을 컴포넌트 수준 스냅샷과 같이 저장"하는 방식을 검토하면 되고, 지금 구조를 바꿀 필요는 없습니다 [Jolt API 이름은 요약].

---

## 3. 엔진별 핵심 아이디어 요약

| 엔진 | Plana가 가져올 만한 것 | 피할 것 |
| --- | --- | --- |
| Unity GameObject | 프리팹 변형·중첩, GUID 기반 에셋 참조 | 콜백 곳곳의 숨은 상태, 도메인 리로드 대기 |
| Unity DOTS | 저작/런타임 분리(Baking), 접근 기반 잡 의존성과 안전 검사 | GameObject와 Entity 두 세계를 오가는 복잡도(현재 통합 작업 중 [확인: "ECS for All" 로드맵]) |
| Godot | Server/RID 2층 구조, `res://` VFS, Jolt 내장 사례 | 노드 상속 계층의 깊이 |
| Bevy | 접근 선언 = 코드, 모호성 검출, Render World 추출, 에셋 소스 이름 | 공식 에디터 부재로 생긴 도구 공백 |
| Flecs | 관계(Pair), REST API + Explorer, 쿼리 언어, 파이프라인 단계 | 공유 후 쓰기 시 복사 프리팹(추적 복잡) |
| O3DE | JSON Patch 프리팹 오버라이드, 별도 프로세스 Asset Processor, Pass Template | EBus 전역 메시징으로 생기는 숨은 의존 |
| Stride | 셰이더 믹스인 조합, 프로세서 패턴 | (특이 사항 없음) |
| Source 2 | 텍스트 소스 → 컴파일 결과 분리, 스키마 기반 필드 메타데이터 [미확인] | 비공개라 세부 판단 불가 |
| Frostbite | FrameGraph(앨리어싱·비동기 컴퓨트) | — |
| Naughty Dog / Destiny | 프레임 파이프라이닝, 추출 단계 분리 | 파이버는 디버깅 비용이 커서 Plana 잡 시스템 규모엔 과함 |
| id Tech | Clustered Forward 일원화, 메인 스레드 없는 잡 구조 [미확인] | — |
| Decima | 에디터와 런타임이 같은 코드 | — |

---

## 4. Plana 로드맵에 주는 교훈

Unreal 비교 문서 3장(조합 쿼리 개선, 청크 단위 병렬 순회, 관찰자 일괄화, 처리 LOD 등)과 겹치는 항목은 빼고, 이 비교에서 새로 나온 것만 적습니다.
우선순위 순입니다.
ROADMAP과 대조한 결과 2·3번은 이미 반영되어 있고, 새로 적을 만한 것은 1번입니다.

1. **스케줄 모호성 검사 (ECS 규모 벤치마크와 함께)**
   - 근거: Bevy 모호성 검출, Unity 잡 안전 시스템.
   - 내용: #64의 실제 접근 기록을 이용해, 같은 단계에서 순서 관계(After/Before)가 없고 쓰기가 겹치는 시스템 쌍을 CTest에서 실패시킵니다.
     의도된 경우는 명시적으로 순서를 주게 합니다.
   - 선행 조건: #64는 "선언 밖 접근"만 검사하고 읽기/쓰기를 구분하지 않습니다.
     `World::Each`이 수정 가능한 참조만 넘기므로, 읽기 전용 접근 API를 먼저 만들고 기존 시스템(약 15개)을 옮겨야 합니다.
   - 효과: 지금은 순차 실행이고 순서 미지정 시 등록 순서로 정해져 결과가 이미 결정적입니다.
     이 검사의 가치는 등록 순서에 숨은 의존을 드러내는 것과, 단계 안 병렬 실행을 켜도 결정성이 깨지지 않는다는 보증입니다.

2. **프리팹 오버라이드 형식 (ROADMAP에 이미 반영됨)**
   - 근거: O3DE JSON Patch, Unity·Godot "바뀐 것만 저장", Flecs 사례(반면교사).
   - 내용: "통일 편집 모델"이 이미 "엔티티 UUID + 필드 경로 단위 변경 세트"로 정해져 있어 새로 정할 것이 없습니다.
     프리팹 인스턴스 오버라이드도 같은 단위를 쓰고, 공유 후 쓰기 시 복사는 하지 않는다는 점만 확인합니다.

3. **에셋 영구 ID (ROADMAP에 이미 반영됨)**
   - 근거: Unity `.meta` GUID, O3DE 소스 UUID, Godot `.import`.
   - 내용: 씬은 파일 경로가 아니라 쿠킹 키로 에셋을 참조하고, ARCHITECTURE 원칙과 Editor 재쿠킹 완료 조건이 안정성을 다룹니다.
     추가 작업이 필요 없습니다.

4. **증분 쿠킹 해시와 쿠커 감시 모드**
   - 근거: Bevy Asset Processor, O3DE Asset Processor.
   - 내용: 매니페스트에 "소스 해시 + 설정 해시 + 쿠커 버전"을 기록하고, 같으면 건너뜁니다.
     `plana_cooker --watch`가 별도 프로세스로 돌며 런타임 Hot Reload에 결과를 넘깁니다.

5. **에이전트용 쿼리 확장 (MCP 확장)**
   - 근거: Flecs REST API/Explorer 쿼리 언어와 통계.
   - 내용: 기존 `world_query`에 필드 값 조건과 계층(`ParentUuid`)·`EntityRef` 관계 순회를 추가하고, `SystemScheduler::Inspect()`에 시스템별 처리 엔티티 수를 더합니다.

6. **렌더 그래프 일시 리소스 앨리어싱과 그래프 덤프 (대기·시간대 작업 전)**
   - 근거: Frostbite FrameGraph, Unity Render Graph Viewer.
   - 내용: 수명이 겹치지 않는 일시 텍스처의 메모리를 공유하고, 패스·리소스·배리어 목록을 `render` `Inspect()`로 내보냅니다.
     비동기 컴퓨트는 프로파일로 이득이 확인될 때만 추가합니다.

7. **시뮬레이션/렌더 파이프라이닝 측정 (Stage 2 이후, 오픈월드 스트리밍 전)**
   - 근거: Naughty Dog, Destiny, Bevy 파이프라인 렌더링.
   - 내용: 이미 있는 `RenderScene` 추출 경계를 이용해 "시뮬레이션 N+1 ∥ 렌더 N"을 옵션으로 켜고, Stage 2 게임에서 프레임 시간 이득과 입력 지연 증가를 함께 측정해 기본값을 정합니다.

8. **씬 쿠킹 (오픈월드 스트리밍에서 측정 후 판단)**
   - 근거: Unity Baking, Source 2 소스/컴파일 분리.
   - 내용: 배포 패키징에 이미 "청크 단위 읽기(스트리밍 대비)"가 있으므로 `.pak` 형식을 미리 정할 근거는 약합니다.
     스트리밍에서 JSON 셀 로드 시간이 실제 병목으로 측정될 때만 바이너리 셀 쿠킹을 검토합니다.

9. **스크립트 VM 대신 재실행 루프 강화 (Stage 2에서 측정)**
   - 근거: Unity 도메인 리로드 문제, Godot/Stride/s&box 핫 리로드.
   - 내용: 스크립트 언어를 추가하지 않는 현 방침을 유지하고, "스냅샷 → 게임 모듈 재빌드 → 재시작 → 복원" 시간을 Stage 2 게이트로 측정합니다.
     이 시간이 문제될 때만 대안을 검토합니다.

**하지 않을 것으로 확인된 것**
- 노드 트리형 객체 모델(Godot), 상속형 컴포넌트 객체(Unity GO/O3DE/Stride): Plana의 "숨은 상태 금지" 원칙과 맞지 않습니다.
- 전역 메시지 버스(O3DE EBus): 의존이 코드에서 보이지 않아 DAG 검사와 결정성에 불리합니다.
- 멀티 백엔드 RHI(Godot, O3DE, Bevy/wgpu): Plana의 단일 Vulkan 결정은 유지합니다.
  셰이더는 Slang이라 나중에 백엔드를 늘려도 자산은 재사용됩니다.

---

## 5. 미확인 목록

- Source 2 엔티티·스키마 시스템의 내부 구조: 공식 문서가 없고 역공학 자료(스키마 덤프)만 있습니다.
- Frostbite의 에셋 데이터베이스와 Schematics의 세부: 공개 발표 일부만 있고 확인하지 못했습니다.
- Decima 에디터의 데이터 형식과 객체 모델: GDC 2017 발표의 요지만 확인했습니다.
- id Tech 7 "메인 스레드 없음": 개발자 발언으로 알려져 있으나 1차 발표 자료에서 확인하지 못했습니다.
- Bevy 0.19 BSN의 세부(저장 형식, 프리팹 오버라이드 방식)와 Bevy 핫패칭 범위: 릴리스 공지 제목 수준만 확인했습니다.
- Unity "ECS for All"(GameObject·Entity 통합)의 현재 범위와 일정: 로드맵 항목과 포럼 상태 공지가 있으나 세부는 확인하지 않았습니다.
- Godot 4.3 `RenderingDevice` 명령 그래프: 릴리스 노트 기억에 근거합니다.

---

## 참고 자료

**사내 엔진 발표**
- Frostbite: [FrameGraph: Extensible Rendering Architecture in Frostbite (GDC 2017)](https://www.gdcvault.com/play/1024612), [슬라이드](https://www.slideshare.net/DICEStudio/framegraph-extensible-rendering-architecture-in-frostbite)
- Naughty Dog: [Parallelizing the Naughty Dog Engine Using Fibers (GDC 2015)](https://gdcvault.com/play/1022187/Parallelizing-the-Naughty-Dog-Engin)
- Bungie Destiny: [Destiny's Multithreaded Rendering Architecture (GDC 2015, PDF)](https://advances.realtimerendering.com/destiny/gdc_2015/Tatarchuk_GDC_2015__Destiny_Renderer_web.pdf), [Multithreading the Entire Destiny Engine (GDC 2015)](https://gdcvault.com/play/1022164/Multithreading)
- id Tech: [Rendering the Hellscape of Doom Eternal (SIGGRAPH 2020, PDF)](https://advances.realtimerendering.com/s2020/RenderingDoomEternal.pdf), [SIGGRAPH 2025 Sousa (PDF)](https://www.advances.realtimerendering.com/s2025/content/SOUSA_SIGGRAPH_2025_Final.pdf)
- Decima: [Creating a Tools Pipeline for Horizon: Zero Dawn (GDC 2017)](https://gdcvault.com/play/1024124/contactUs), [Decima Engine: Advances in Lighting and AA](https://www.guerrilla-games.com/read/decima-engine-advances-in-lighting-and-aa)

**Unity**
- [Entities: Archetypes](https://docs.unity3d.com/Packages/com.unity.entities@1.3/manual/concepts-archetypes.html), [Baking overview](https://docs.unity3d.com/Packages/com.unity.entities@1.2/manual/baking-overview.html), [Subscenes](https://docs.unity3d.com/Packages/com.unity.entities@1.3/manual/conversion-subscenes.html)
- [Job system safety system](https://docs.unity3d.com/2022.1/Documentation/Manual/JobSystemNativeContainer.html)
- [URP Render Graph (Unity 6)](https://docs.unity3d.com/6/Documentation/Manual/urp/render-graph.html)
- [ECS for All 로드맵](https://activation.unity3d.com/roadmap/2700-ecs-for-all), [ECS Development Status - December 2025](https://discussions.unity.com/t/ecs-development-status-december-2025/1699284/1)

**Godot**
- [Why isn't Godot an ECS-based game engine?](https://godotengine.org/article/why-isnt-godot-ecs-based-game-engine/)
- [Why does Godot use servers and RIDs?](https://godotengine.org/article/why-does-godot-use-servers-and-rids), [Optimization using Servers](https://docs.godotengine.org/en/stable/tutorials/performance/using_servers.html)
- [Using Jolt Physics](https://docs.godotengine.org/en/stable/tutorials/physics/using_jolt_physics.html)

**Bevy**
- [bevy_ecs storage (Table / SparseSet)](https://docs.rs/crate/bevy_ecs/latest/source/src/storage/mod.rs), [schedule.rs (ambiguity detection)](https://docs.rs/bevy_ecs/latest/src/bevy_ecs/schedule/schedule.rs.html)
- [ExtractSchedule](https://docs.rs/bevy_render/0.16.1/bevy_render/struct.ExtractSchedule.html)
- [Bevy 0.12 (Asset Processor)](https://bevy.org/news/bevy-0-12/), [Bevy 0.19 (next-gen scenes)](https://bevy.org/news/bevy-0-19/)

**Flecs**
- [Flecs 저장소·문서](https://github.com/SanderMertens/flecs), [Flecs Explorer](https://github.com/flecs-hub/explorer)

**O3DE**
- [Prefab 아키텍처](https://docs.o3de.org/docs/engine-dev/architecture/prefabs/), [The Journey to Prefabs (AWS)](https://aws.amazon.com/blogs/gametech/the-journey-to-prefabs)
- [Atom Pass System](https://docs.o3de.org/docs/atom-guide/dev-guide/passes/pass-system/), [Pass Template 파일 명세](https://docs.o3de.org/docs/atom-guide/dev-guide/passes/pass-template-file-spec/)

**Stride**
- [Announcing Stride 4.2](https://www.stride3d.net/blog/announcing-stride-4-2-in-dotnet-8/), [Stride 4.2 Release notes](https://doc.stride3d.net/4.2/en/ReleaseNotes)

**Source 2**
- [Asset System (Valve Developer Community)](https://developer.valvesoftware.com/wiki/Asset_System), [VMDL](https://developer.valvesoftware.com/wiki/VMDL)
- [CS2 스키마 덤프(역공학, 비공식)](https://s2v.app/SchemaExplorer/cs2)
