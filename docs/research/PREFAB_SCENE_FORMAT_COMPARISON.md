# 프리팹·씬 형식 비교: Godot · Unity · Bevy BSN · O3DE · Stride · USD

> 기준: PlanaEngine `main` e128321(C++로 만들던 때).
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> 이미 다른 문서에서 정한 결론은 반복하지 않습니다: 오버라이드 단위 "엔티티 UUID + 필드 경로"와 공유 후 쓰기 시 복사 안 함([GAME_ENGINE_DESIGN_COMPARISON.md](GAME_ENGINE_DESIGN_COMPARISON.md) 2.7), 템플릿은 월드 밖·인스턴스 `Uuid = Hash(루트, 로컬)`·내부 참조 재매핑·인스턴스 단위 파괴·중첩 평탄화([UNITY_ECS_COMPARISON.md](UNITY_ECS_COMPARISON.md) 2.6), BSN 패치 합성·해석 결과 캐시·준비 완료 콜백·부모 삭제 시 하위 트리 삭제([BEVY_ECS_COMPARISON.md](BEVY_ECS_COMPARISON.md) 2.8, ROADMAP 프리팹에 반영됨).
> 여기서는 그 결론들이 **아직 정하지 않은 다섯 가지**만 봅니다: (1) 오버라이드가 "명시적 기록"인지 "값 차이"인지, (2) 엔티티 추가·삭제 같은 구조 오버라이드, (3) 중첩·변형(Variant)에서 누가 이기는지, (4) 원본이 바뀌어 대상이 사라진 오버라이드 처리, (5) 배열 필드.

## 0. 범위와 출처 표기

**대상**: Godot `master`(4.6 이후 `unique_id` 포함), Unity 6.6 매뉴얼(PrefabInstance YAML, Unused overrides), Bevy `main`의 `bevy_scene`(0.20.1 이후), O3DE 프리팹 아키텍처 문서, Stride 매뉴얼(Asset introspection)과 2016 블로그, OpenUSD 용어집.
Unreal은 공식 문서를 이번에 열지 못해 표에서 뺐습니다(5장).

**Plana 쪽 기준**: `main` da21f89의 `content/scenes/*.scene.json`(schema_version 2), `engine/world/src/SceneSerializer.cpp`, ROADMAP 프리팹 마일스톤.

**출처 표기**
- **[소스]**: 해당 엔진 소스 코드를 직접 읽음
- **[문서]**: 공식 문서·용어집 원문을 읽음
- **[추론]**: 위 사실에서 끌어낸 판단.
  Plana 제안은 모두 추론입니다.
- **[미확인]**: 널리 알려졌지만 이번에 원문으로 확인하지 못함

---

## 1. 요약 표

| 엔진 | 인스턴스 안 엔티티 식별 | 오버라이드 기록 방식 | 구조 오버라이드 | 원본에서 대상이 사라지면 |
| --- | --- | --- | --- | --- |
| Godot | 노드 이름 경로 + 4.6부터 노드별 `unique_id`(중첩은 ID 경로) [소스] | **값 차이**: 상속값과 다르면 저장, 같으면 저장 안 함(예외: 고정 `pinned`) [소스] | 노드 추가 가능, 상속 노드 삭제 불가(그래서 기록 없음) [추론] | 이름으로 못 찾으면 ID로 재탐색, 그래도 없으면 경고 후 무시 [소스] |
| Unity | 원본 객체 참조(`target`) + 씬 쪽 "stripped" 자리표시 객체 [문서] | **명시적 목록** `m_Modifications`(target, propertyPath, value, objectReference) [문서] | 컴포넌트·자식 추가/삭제 목록 4개 [문서] | "Unused override"로 **파일에 남김**, 자동 정리 안 함, 수동 제거 메뉴 [문서] |
| Bevy BSN | 같은 `bsn!` 범위 안 `#Name`만 [문서] | 코드 안 명시적 패치 [문서] | 포함한 씬의 자식 뒤에 **덧붙임**(일치시키지 않음) [소스] | 해당 없음(코드라 컴파일 오류) [추론] |
| O3DE | 엔티티 별칭(alias) 키 `Entity_[…]`, 컴포넌트 `Component_[id]` [문서] | 표준 JSON Patch 배열, 편집 전후 DOM 차이로 생성 [문서] | JSON Patch `add`/`remove` [문서] | 이번에 확인 못 함 |
| Stride | 컬렉션 항목마다 32자리 ID [문서] | 값 전체를 쓰고 **오버라이드된 멤버에 `*` 표시** [문서] | 항목 삭제는 `~(Deleted)` 표시 [문서] | 기반과 재조정: 빠진 항목 복원, `*` 없는 항목은 기반 값으로 덮음 [문서] |
| USD | 프림 경로(이름) [문서] | 레이어의 `over` 프림에 **명시적 의견(opinion)** [문서] | 비활성화로 숨김, `relocates`로 이름 변경·이동 [문서] | `over`는 "speculative": 대상이 없으면 조용히 무시 [문서] |

---

## 2. 엔진별 사실

### 2.1 Godot: 값 차이 저장과 4.6의 노드 ID

**저장 규칙 [소스]** (`scene/resources/packed_scene.cpp`, `SceneState::_parse_node`)
- 인스턴스·상속 씬의 노드는 속성마다 `PropertyUtils::get_property_default_value(..., states_stack)`로 **상속 체인이 주는 값**을 구하고, 현재 값이 그와 다르지 않으면 저장하지 않습니다(`!is_property_value_different` → `continue`).
  즉 "오버라이드"라는 별도 표시 없이 **값이 다르면 오버라이드**입니다.
- 예외는 고정 속성입니다.
  노드 메타 `_edit_pinned_properties_`에 든 속성은 값이 같아도 저장합니다.
  값 차이 방식만으로는 "원본과 같은 값으로 고정"을 표현할 수 없어서 생긴 장치입니다 [추론].
- 인스턴스 안 자식 노드는 기본적으로 편집 대상이 아니고, 사용자가 "Editable Children"을 켠 인스턴스 경로만 `editable_instances` 목록으로 저장됩니다 [소스].

**노드 식별 [문서·소스]**
- TSCN 문서: 노드 머리에 "a unique ID (used to track nodes even if they are moved or renamed)"가 있고 "only present in scenes saved with Godot 4.6 or later"입니다([tscn.rst](https://github.com/godotengine/godot-docs/blob/master/engine_details/file_formats/tscn.rst)).
- ID는 저장할 때 없거나 충돌하면 `ResourceUID::create_id()`의 31비트 난수로 새로 붙입니다.
  같은 씬을 여러 번 인스턴스하면 충돌이 "always" 생기므로 저장 시 다시 배정한다고 주석에 적혀 있습니다 [소스].
- 중첩 인스턴스 안 노드는 owner 체인을 따라 모은 **ID 경로**(`parent_id_path`, `owner_uid_path`)로 가리킵니다 [소스].
- 로드는 먼저 **이름**으로 찾고, 못 찾으면 ID로 하위를 깊이 탐색합니다.
  이때 "A node in the scene this one inherits from has been removed or moved ...
  Please re-save this scene" 경고를 냅니다.
  ID로도 못 찾으면 "was modified from inside an instance, but it has vanished" 경고 후 그 노드의 오버라이드를 무시합니다 [소스].

**읽을 점 [추론]**: Godot은 오랫동안 이름 경로만으로 오버라이드를 걸었고, 원본에서 노드 이름을 바꾸거나 옮기면 상속 씬의 오버라이드가 끊기는 문제를 4.6에 와서 ID로 보완했습니다.
그런데도 1차 조회는 이름이고 ID는 복구 경로입니다.
처음부터 엔티티 `Uuid`를 키로 쓰는 Plana는 이 문제를 겪지 않습니다.
대신 "이름이 같은데 다른 엔티티"를 구분할 수 있다는 장점을 지키려면 **프리팹 안 로컬 `Uuid`를 절대 다시 만들지 않는 규칙**이 필요합니다(3.1).

### 2.2 Unity: 명시적 수정 목록과 Unused overrides

**저장 형식 [문서]** ([YAML prefab serialization](https://docs.unity3d.com/Manual/yaml-prefab-serialization.html), [예제](https://docs.unity3d.com/Manual/yaml-prefab-example.html), 6000.6)
- 씬의 프리팹 인스턴스는 `PrefabInstance`(클래스 1001) 객체 하나이고, `m_SourcePrefab`이 원본 GUID, `m_Modification` 아래에 `m_TransformParent`, `m_Modifications`, `m_RemovedComponents`, `m_RemovedGameObjects`, `m_AddedGameObjects`, `m_AddedComponents`가 있습니다.
  비어 있어도 빈 목록을 씁니다.
- `m_Modifications` 항목은 `target`(원본 프리팹 안 객체 참조), `propertyPath`(예 `m_LocalPosition.x`), `value`(문자열), `objectReference` 네 필드입니다.
  필드 하나가 항목 하나입니다.
- 씬 안 다른 객체가 인스턴스 내부 객체를 가리켜야 할 때만 `m_CorrespondingSourceObject`·`m_PrefabInstance`를 가진 "stripped" 자리표시 객체를 씁니다.
  그 fileID를 인스턴스 ID와 원본 fileID로 계산한다는 설명은 매뉴얼에 없습니다 [미확인].
- **Variant**는 루트가 `PrefabInstance`인 프리팹 파일이며, 기반과 다른 점을 "using the same format as any other prefab instance"로 기록합니다.
  인스턴스와 변형이 형식 하나를 공유합니다.

**오버라이드 규칙 [문서]** ([Prefab instance overrides](https://docs.unity3d.com/Manual/PrefabInstanceOverrides.html))
- 종류는 속성 값, 컴포넌트 추가/삭제, 자식 GameObject 추가/삭제 세 가지입니다.
- "An overridden property value on a prefab instance always takes precedence over the value from the prefab asset."
- 루트의 Position·Rotation은 원본과 달라도 "aren't an explicit override"입니다.
  인스턴스마다 당연히 다르므로 항상 인스턴스 데이터로 취급합니다.
- 배열 항목 오버라이드는 "at the entry's position in the serialized collection"에 기록되므로, 원본 배열 구조가 바뀌면 오버라이드가 다른 항목에 붙을 수 있다고 매뉴얼이 직접 경고합니다.

**원본이 바뀌었을 때 [문서]** ([Unused overrides](https://docs.unity3d.com/Manual/UnusedOverrides.html))
- 대상 객체가 없어지거나 속성 경로가 알 수 없게 되면(필드 삭제·이름 변경) 그 오버라이드는 "unused"가 됩니다.
- "Unity stores the unused override data in the scene file ... doesn't automatically clean up".
  정리는 Inspector나 Hierarchy의 "Remove Unused Overrides"로 사람이 하고, 지운 내용은 에디터 로그에 남깁니다.
- 필드 이름 변경에는 `FormerlySerializedAs`로 옛 이름을 남겨 오버라이드를 살리라고 권합니다.

### 2.3 Bevy BSN: 자식은 덧붙이기

이미 [BEVY_ECS_COMPARISON.md](BEVY_ECS_COMPARISON.md) 2.8에서 다룬 패치 합성·캐시·`#Name`·`.bsn` 미지원은 빼고, 이번에 새로 확인한 것만 적습니다.
- `ResolvedScene` 문서 주석: 캐시된(포함한) 씬이 "including its related scenes" 먼저 적용되고 "_Then_ this ResolvedScene is applied"입니다.
  즉 포함한 씬의 자식과 지금 씬의 자식이 **모두 생성**되며, 같은 자식을 찾아 필드를 덮는 경로는 없습니다 [소스] ([resolved_scene.rs](https://github.com/bevyengine/bevy/blob/main/crates/bevy_scene/src/resolved_scene.rs)).
- 계층형 묶음을 재사용·패치하는 단위는 `SceneComponent`이고, 자식 엔티티를 가진 묶음은 이것을 쓰라고 권합니다 [소스] ([bevy_scene/lib.rs](https://github.com/bevyengine/bevy/blob/main/crates/bevy_scene/src/lib.rs)).
- `main`에서도 "Bevy does not currently have support for `.bsn` files"이고, 미래의 `.bsn`은 "will not support expressions or other dynamic features directly"입니다 [소스].

**읽을 점 [추론]**: BSN은 "원본 프리팹 안 특정 자식의 필드 하나"를 바꾸는 저장 형식이 아직 없습니다.
이는 사람이 코드로 씬을 쓰는 모델이라 필요가 적기 때문입니다.
편집 결과를 파일에 되쓰는 Plana에는 참고할 형식이 아닙니다.

### 2.4 O3DE: JSON Patch 링크

[O3DE Prefab System](https://github.com/o3de/o3de.org/blob/main/content/docs/engine-dev/architecture/prefabs/_index.md) [문서]
- 중첩 인스턴스는 파일에 `"Instances": { "Instance_[…]": { "Source": "Prefabs/Wheel.prefab", "Patches": [...] } }`만 남기고, 로드 때 원본 템플릿으로 펼쳤다가 저장 때 다시 접습니다.
- 패치 경로는 엔티티·컴포넌트 **별칭**으로 씁니다.
  예: `/ContainerEntity/Components/Component_[16182207544533401071]/Transform Data/Translate/1`.
  벡터 성분 하나(인덱스 `1`)가 패치 하나입니다.
- 패치는 사람이 쓰지 않고, 편집 전후 인스턴스(또는 엔티티) DOM을 직렬화해 **차이로 생성**합니다.
  최신 개발 브랜치는 링크가 DOM 대신 `PrefabOverridePrefixTree`를 들고 DOM을 즉석에서 만든다고 적혀 있습니다(Prefab Override 기능).

**읽을 점 [추론]**: JSON Patch는 **배열**이라 순서가 있고, 두 사람이 같은 인스턴스에 패치를 더하면 같은 줄 근처에서 충돌하기 쉽습니다.
O3DE가 접두사 트리로 옮겨간 것도 경로 단위 조회·삭제가 배열보다 편해서일 가능성이 큽니다(문서는 이유를 적지 않음).

### 2.5 Stride: 값 전체 + `*` 표시

[Asset introspection](https://doc.stride3d.net/latest/en/manual/engine/asset-introspection.html) [문서]
- 파생 에셋(Archetype 파생, 씬 안 프리팹 인스턴스)은 값 전체를 쓰고, 오버라이드된 속성 이름 끝에 `*`를 붙입니다.
- 컬렉션은 항목마다 32자리 16진 ID를 키로 씁니다.
  덮은 항목 `309e…*: Hi`, 추가 항목 `cfce…*: Override`, 삭제 항목 `1da8…: ~(Deleted)`.
- 기반과의 재조정은 "each time a change occurs in an asset"와 초기화 때 돌고, 빠진 항목은 다시 넣고, 값이 다르지만 `*`가 없는 항목은 기반 값으로 덮고, `*` 항목은 건드리지 않습니다.
- 2016 블로그: 프리팹 인스턴스는 엔티티 사본을 만들고 원본의 해당 엔티티와 연결하며, 원본 수정은 인스턴스에 자동 반영되고 인스턴스 쪽 변경은 남습니다([블로그](https://www.stride3d.net/blog/feature-spotlight-archetypes-prefabs-and-nested-prefabs/), 2016이라 세부는 낡았을 수 있음).

**읽을 점 [추론]**: Stride 방식은 파일만 읽어도 완성된 값이 보인다는 장점이 있지만, 원본을 고칠 때마다 모든 인스턴스 파일이 재조정으로 바뀔 수 있어 diff가 넓어집니다.
필드 단위 Patch-Back으로 diff를 좁힌 Plana 방향과 맞지 않습니다.
다만 **배열 항목에 ID를 주는 방식**은 Unity가 경고한 "위치 기반 오버라이드" 문제의 표준 해법입니다.

### 2.6 USD: 강도 순서와 이름 변경

[OpenUSD 용어집](https://github.com/PixarAnimationStudios/OpenUSD/blob/release/docs/glossary.rst) [문서]
- 합성 강도 순서 **LIVERPS**: Local, Inherits, VariantSets, Relocates, References, Payload, Specializes.
  값은 "strongest opinion wins"로, 로컬(가장 바깥) 레이어가 가장 강합니다.
- `over`는 덮기 전용 프림 지정자이고 "speculative"입니다.
  정의된 프림 위에 합성되면 의견이 반영되고, 그런 프림이 없으면 순회에 나타나지 않습니다.
  즉 대상이 사라진 오버라이드는 오류 없이 조용히 효력을 잃습니다.
- `relocates`는 합성으로 들어온 프림을 원본을 고치지 않고 "non-destructively reparent or rename"하는 경로 매핑입니다.
  경로(이름)로 식별하는 형식이라 이름 변경 전용 장치가 따로 필요했습니다.

---

## 3. Plana 프리팹에 주는 제안 [추론]

프리팹 계획이 이미 정한 것(필드 단위 변경 세트, 인스턴스 수정은 씬 오버라이드, `prefab.apply`, 해석 캐시, 준비 완료 콜백)은 전제로 두고, 그 위에서 **형식 결정이 남은 부분**만 적습니다.

### 3.1 식별: 로컬 `Uuid` 고정과 중첩 해시 체인

- 프리팹 파일 안 엔티티는 지금 씬처럼 각자 `uuid`를 가지며, **에이전트·Editor·`prefab.apply`가 이 값을 다시 만들지 않는다**는 규칙을 둡니다.
  Godot이 이름 → ID로 옮겨가며 겪은 일(2.1)을 처음부터 피하는 조건입니다.
- 중첩은 Godot ID 경로(`parent_id_path`)와 같은 구조를 해시 체인으로 접습니다: `Hash(Hash(씬 인스턴스 루트, 중첩 인스턴스 로컬 Uuid), 안쪽 로컬 Uuid)`.
  기존 제안 `Hash(루트, 로컬)`을 단계마다 반복하는 것이며, 중첩 깊이와 상관없이 런타임 키는 `Uuid` 하나입니다.
- **파일 키와 런타임 키를 나눕니다.**
  런타임 변경 세트는 해시된 `Uuid`를 쓰고, 파일에는 `"인스턴스 루트 Uuid" + "프리팹 로컬 Uuid 경로"`를 씁니다.
  해시값만 파일에 쓰면 사람과 에이전트가 diff에서 어느 엔티티인지 알 수 없고, 원본 프리팹을 다른 것으로 바꿨을 때 고아 판정(3.4)도 못 합니다.

### 3.2 오버라이드는 "명시적 기록"(Unity·Stride·USD 방식), 값 차이 방식은 쓰지 않음

- Godot식 값 차이는 "원본과 같은 값으로 고정"을 표현하지 못해 `pinned`를 따로 붙였습니다(2.1).
  Unity `m_Modifications`, Stride `*`, USD `over`는 모두 **"이 필드는 인스턴스가 정한다"는 사실 자체**를 기록합니다.
- Plana 변경 세트는 이미 "건드린 필드" 단위라 명시적 기록과 맞습니다.
  저장할 때 값이 원본과 같아도 지우지 않고 남기며, 지우는 것은 되돌리기 명령뿐입니다.
- 따라서 `prefab.apply`(인스턴스 → 원본)의 짝으로 **`prefab.revert`(오버라이드 제거 → 원본 값으로 복귀)** 가 필요합니다.
  ROADMAP 프리팹 명령 목록에는 아직 없습니다.

### 3.3 구조 오버라이드: 추가는 일반 엔티티로, 삭제만 기록

Unity는 추가·삭제 목록 4개를 둡니다(2.2).
Plana는 인스턴스 안 `Uuid`가 결정적이라 더 단순하게 갈 수 있습니다.
- **엔티티 추가**: 씬의 평범한 엔티티로 저장하고 `parent_uuid`가 인스턴스 안 엔티티의 해시 `Uuid`를 가리키면 끝입니다.
  별도 "추가" 목록이 필요 없습니다.
- **컴포넌트 추가**: 컴포넌트 전체를 값으로 가진 오버라이드 항목 하나(필드 전부 명시)로 표현합니다.
- **삭제**: 엔티티·컴포넌트 삭제는 `removed` 목록(로컬 `Uuid` 경로, 또는 경로 + 컴포넌트 이름)으로 남깁니다.
  Stride `~(Deleted)`, Unity `m_RemovedGameObjects`와 같은 역할입니다.
  USD처럼 "비활성"으로 숨기는 방식은 비활성 엔티티를 모든 쿼리가 의식해야 해서 Unity 문서 2.6의 "템플릿 월드 밖" 결론과 어긋납니다.
- 인스턴스 루트 `Transform`(위치·회전·스케일·`parent_uuid`)은 Unity처럼 오버라이드가 아니라 **인스턴스 자체 데이터**로 둡니다.
  원본 루트 Transform이 바뀌어도 배치된 인스턴스가 움직이면 안 되기 때문입니다.

### 3.4 원본이 바뀌어 대상이 사라진 오버라이드: 지우지 말고 검사가 알림

| 방식 | 엔진 |
| --- | --- |
| 파일에 남기고 사람이 정리 | Unity |
| 경고 후 다음 저장 때 사라짐 | Godot |
| 조용히 무시 | USD |

- Plana는 Unity 쪽이 맞습니다.
  사람이 코드를 안 보고 에이전트가 프리팹을 자주 고치므로, 조용히 사라지면 "왜 이 가로등만 색이 원래대로 돌아왔지"를 아무도 추적하지 못합니다.
- 제안: 고아 오버라이드는 로드 때 건너뛰되 파일에 남기고, 기존 콘텐츠 검사(`plana_content_paths_check`와 같은 CTest)에 **"고아 오버라이드 있음"을 실패로 보고**하는 검사를 더합니다.
  정리는 에이전트 명령(예: `prefab.prune`)으로 명시적으로 합니다.
  Godot의 "re-save to fix" 경고처럼 저장 때 몰래 지우지 않습니다.
- **필드 이름 변경**: Plana는 `schema_version`을 올리고 `scripts/migrate_*.py`로 씬을 바꿉니다(`SceneSerializer.cpp`).
  오버라이드도 필드 경로를 담으므로, 같은 마이그레이션 스크립트가 `.prefab.json`과 씬의 오버라이드 경로까지 고쳐야 합니다.
  Unity `FormerlySerializedAs`에 해당하는 런타임 별칭은 두지 않고, 마이그레이션을 한 곳에서 끝내는 지금 방식을 오버라이드로 넓히는 것이 단순합니다.

### 3.5 배열 필드: 벡터는 통째로, 객체 배열은 항목 ID 전까지 금지

- 현재 커밋된 모든 씬에서 컴포넌트 필드의 배열은 숫자 벡터(위치·회전·색)뿐이고, 객체 배열이나 중첩 객체는 없습니다(`content/`·`games/*/content/` 전수 확인).
- 숫자 벡터는 O3DE처럼 성분별(`Translate/1`)로 오버라이드하지 않고 **필드 하나 = 값 하나**로 통째로 덮습니다.
  쿼터니언 성분 하나만 덮이면 정규화가 깨지고, 변경 세트 단위와도 맞지 않습니다.
- 앞으로 객체 배열 필드(예: 여러 머티리얼 슬롯, 경로 점 목록)가 생기면 Unity가 경고한 위치 기반 문제가 생깁니다.
  그때 Stride처럼 **항목마다 안정 ID**를 주거나, 그 필드는 통째로만 오버라이드하도록 반사 메타데이터로 표시합니다.
  그 전까지 오버라이드 가능 컴포넌트에 객체 배열 필드를 추가하지 않는다는 규칙이면 충분합니다.

### 3.6 변형(Variant)과 우선순위: 형식 하나, 바깥이 이김

- Unity 변형은 "루트가 프리팹 인스턴스인 프리팹"이고 인스턴스와 **같은 형식**입니다(2.2).
  Plana도 `.prefab.json`에 `base` 프리팹 + 오버라이드를 허용하면 변형이 별도 개념 없이 생깁니다.
  씬 인스턴스, 중첩 인스턴스, 변형이 모두 "원본 + 오버라이드 블록"입니다.
- 우선순위는 USD LIVERPS의 "로컬(바깥)이 가장 강함"을 따릅니다: 원본 → 변형 → 바깥 프리팹의 중첩 오버라이드 → 씬 인스턴스 오버라이드 → 런타임 미저장 변경.
  Unity 매뉴얼은 중첩 사이 우선순위를 명시하지 않았지만(이번에 찾지 못함), 이 순서가 "가까운 쪽이 이긴다"는 직관과 맞고 에이전트에게 설명하기도 쉽습니다.
- 해석 캐시(ROADMAP 반영됨)는 이 순서대로 바깥까지 접은 결과를 프리팹 단위로 캐시하고, 씬 인스턴스 오버라이드만 스폰 때 얹으면 됩니다.
  변형의 기반 프리팹이 바뀌면 그 변형 캐시도 함께 버려야 합니다(의존 그래프 무효화).

### 3.7 파일 모양: 배열 대신 정렬된 맵

O3DE JSON Patch는 배열이라 병합 충돌이 잦을 수 있습니다(2.4).
Plana 정규 JSON 포맷(키 정렬, `core::ToCanonicalJsonText`)과 맞추려면 오버라이드를 **대상 → 컴포넌트 → 필드** 맵으로 둡니다.
두 사람이 다른 엔티티를 고치면 다른 키라 충돌하지 않습니다.
예시(형식 제안일 뿐 확정 아님):

```json
{
  "name": "StreetLamp_03",
  "uuid": "018f3a70-0000-4000-8000-000000000031",
  "prefab": "game://prefabs/street_lamp.prefab.json",
  "components": {
    "Transform": { "position": [12.0, 0.0, -4.0], "rotation": [1.0, 0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0], "parent_uuid": "00000000-0000-0000-0000-000000000000" }
  },
  "overrides": {
    "018f3a70-0000-4000-8000-0000000000a2": {
      "PointLight": { "color": [1.0, 0.8, 0.6], "intensity": 3.5 }
    },
    "018f3a70-0000-4000-8000-0000000000b1/018f3a70-0000-4000-8000-0000000000c4": {
      "MeshRenderer": { "model": "street_kit/lamp_head_broken" }
    }
  },
  "removed": [
    "018f3a70-0000-4000-8000-0000000000a7"
  ]
}
```

- `components`는 인스턴스 루트 자체 데이터(3.3), `overrides` 키는 프리팹 로컬 `Uuid` 경로(중첩은 `/`로 연결, 3.1), `removed`는 삭제 기록입니다.
- 런타임은 로드 때 이 키를 해시 `Uuid`로 바꿔 변경 세트와 같은 단위로 다루고, 저장 때 거꾸로 바꿉니다.

---

## 4. ROADMAP 대조

ROADMAP 프리팹 계획과 대조했습니다.
**사용자 결정**: 프리팹은 인스턴스 오버라이드 없이 시작합니다.
ROADMAP에는 1번의 UUID 규칙(로컬 Uuid 재생성 금지, `Hash(루트, 로컬)` 반복)과 "인스턴스 안 수정은 원본에 저장"만 반영했고, 2~7번은 오버라이드를 추가할 때 다시 봅니다.

| # | 항목 | ROADMAP 상태 | 제안 시점 |
| --- | --- | --- | --- |
| 1 | 프리팹 로컬 `Uuid`는 재생성 금지, 중첩은 해시 체인, 파일 키는 "루트 + 로컬 Uuid 경로" (3.1) | `Hash(루트, 로컬)`은 Unity 문서 제안. 중첩·파일 키 규칙은 없음 | 프리팹 형식 설계 때 |
| 2 | 오버라이드는 명시적 기록(값이 같아도 유지), `prefab.revert` 추가 (3.2) | `prefab.apply`만 있음 | 에이전트 프리팹 명령 확장 때 |
| 3 | 구조 오버라이드: 추가는 일반 엔티티 + `parent_uuid`, 삭제는 `removed` 목록, 루트 Transform은 인스턴스 데이터 (3.3) | "컴포넌트 오버라이드"만 언급 | 프리팹 형식 설계 때 |
| 4 | 고아 오버라이드는 파일에 남기고 CTest 검사로 실패 보고, 명시적 정리 명령. 마이그레이션 스크립트가 오버라이드 경로도 고침 (3.4) | 없음 | 프리팹 구현 때 |
| 5 | 벡터 필드는 통째로 오버라이드, 객체 배열은 항목 ID 도입 전까지 오버라이드 가능 컴포넌트에 금지 (3.5) | 없음 | 프리팹 구현 때 |
| 6 | 변형 = `base` + 오버라이드(같은 형식), 우선순위 원본 → 변형 → 중첩 → 씬 → 미저장 변경, 기반 변경 시 변형 캐시도 무효화 (3.6) | 변형 언급 없음, 해석 캐시는 반영됨 | 프리팹. 변형은 필요할 때까지 미뤄도 됨(사용자 판단) |
| 7 | 오버라이드는 정렬된 맵(대상 → 컴포넌트 → 필드), JSON Patch 배열 쓰지 않음 (3.7) | 정규 JSON 포맷(PR #20)은 있음 | 프리팹 형식 설계 때 |

---

## 5. 확인하지 못한 것

- **Unreal**: 레벨 액터가 아키타입(CDO·블루프린트 기본값)과 다른 속성만 저장하는 델타 직렬화, Level Instance·Packed Level Actor, 기본값 변경 시 "옛 기본값과 같은 인스턴스만 따라감" 전파 규칙은 널리 알려졌지만 이번에 공식 문서를 열지 못했습니다 [미확인].
  마지막 규칙이 맞다면 Godot과 같은 값 차이 방식의 변형입니다.
- **Unity stripped 객체 fileID 계산식**과 **Unused overrides 도입 버전**: 매뉴얼에 없습니다.
- **Unity 중첩 프리팹 사이 우선순위**: 이번에 읽은 매뉴얼 네 쪽에는 명시가 없습니다.
- **Godot 4.6 업그레이드 문서**의 `unique_id` 관련 설명: 페이지 본문을 읽지 못해, TSCN 문서와 소스로만 확인했습니다.
- **O3DE**의 원본에서 사라진 엔티티를 가리키는 패치 처리.

---

## 6. 출처

- Godot: [tscn.rst](https://github.com/godotengine/godot-docs/blob/master/engine_details/file_formats/tscn.rst), [packed_scene.cpp](https://github.com/godotengine/godot/blob/master/scene/resources/packed_scene.cpp), [resource_format_text.cpp](https://github.com/godotengine/godot/blob/master/scene/resources/resource_format_text.cpp), [property_utils.cpp](https://github.com/godotengine/godot/blob/master/scene/property_utils.cpp)
- Unity 6.6 매뉴얼: [YAML prefab serialization](https://docs.unity3d.com/Manual/yaml-prefab-serialization.html), [YAML prefab example](https://docs.unity3d.com/Manual/yaml-prefab-example.html), [Prefab instance overrides](https://docs.unity3d.com/Manual/PrefabInstanceOverrides.html), [Unused overrides](https://docs.unity3d.com/Manual/UnusedOverrides.html)
- Bevy `main`: [bevy_scene/lib.rs](https://github.com/bevyengine/bevy/blob/main/crates/bevy_scene/src/lib.rs), [resolved_scene.rs](https://github.com/bevyengine/bevy/blob/main/crates/bevy_scene/src/resolved_scene.rs)
- O3DE: [Prefab System 아키텍처](https://github.com/o3de/o3de.org/blob/main/content/docs/engine-dev/architecture/prefabs/_index.md)
- Stride: [Asset introspection](https://doc.stride3d.net/latest/en/manual/engine/asset-introspection.html), [Feature Spotlight: Archetypes, Prefabs, and Nested Prefabs (2016)](https://www.stride3d.net/blog/feature-spotlight-archetypes-prefabs-and-nested-prefabs/)
- OpenUSD: [glossary.rst](https://github.com/PixarAnimationStudios/OpenUSD/blob/release/docs/glossary.rst) (LIVERPS, Over, Relocates)
