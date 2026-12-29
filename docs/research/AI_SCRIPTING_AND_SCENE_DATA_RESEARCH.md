# AI 친화적 스크립팅 및 씬·데이터 구조 리서치

> 기준: PlanaEngine `main` 9fa5497f(C++로 만들던 때).
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> 기존 비교 문서의 결론은 반복하지 않습니다: 엔진 전반 비교와 "스크립트 VM 대신 재실행 루프 강화" 초기 방침([GAME_ENGINE_DESIGN_COMPARISON.md](GAME_ENGINE_DESIGN_COMPARISON.md)), 프리팹 오버라이드의 UUID·구조·변형·정렬 맵 규칙([PREFAB_SCENE_FORMAT_COMPARISON.md](PREFAB_SCENE_FORMAT_COMPARISON.md)), Stage 2 편집 불편 목록([STAGE2_EDIT_PAIN_POINTS.md](STAGE2_EDIT_PAIN_POINTS.md)).

## 0. 범위와 출처 표기

**질문**: AI 에이전트가 Godot 엔진을 잘 다루는 비결 중 스크립트와 씬·데이터 구조에 해당하는 요소는 무엇이며, 이를 PlanaEngine의 핵심 불변식(결정성, `WriteKey` 단일 쓰기 주인, 리플레이·되감기, 멀티플레이 준비, 단일 경로 원칙)을 깨지 않고 어떻게 흡수할 수 있는가?

**대상**: Godot 4(GDScript, `.tscn`), Luau(`--!strict`, 샌드박스, C++ 임베딩), TypeScript(QuickJS/WASM), PlanaEngine 현재 코드(`engine/core/include/plana/core/Reflection.h`, `games/first_person_sample/content/scenes/first_person_sample.scene.json`, `games/horror_sample/src/Doors.cpp`).

**출처 표기**
- **[소스]**: 저장소 소스 코드를 직접 읽음
- **[문서]**: 공식 문서를 확인함
- **[추론]**: 확인한 사실에서 끌어낸 설계 판단
- **[미확인]**: 널리 알려졌으나 이번에 공식 문서 원문이나 벤치마크를 직접 측정하지 못함

---

## 1. AI가 Godot을 잘 다루는 이유와 그 한계

Godot이 AI 코딩 에이전트에게 높은 생산성을 주는 이유는 GDScript 단독의 문법보다 **스크립트와 텍스트 씬이 얇은 경계로 맞물린 구조**에 있습니다 [추론].

### 1.1 AI에게 유리한 요소

- **Python 유사 문법과 낮은 토큰 비용**: GDScript는 들여쓰기 기반의 Python 유사 문법을 써서 LLM의 생성 정확도가 높고, 헤더·바인딩·직렬화 보일러플레이트가 거의 없습니다 [문서·추론].
- **엔진 개념의 언어 내장**: `@export`, `@onready`, `signal`, `await`, `$NodePath`가 언어 문법에 직접 들어 있어, AI가 별도 매크로나 리플렉션 등록 코드를 빠뜨릴 여지가 적습니다 [문서·추론].
- **1 파일 = 1 클래스의 평탄한 구조**: 파일 상단의 `extends CharacterBody3D` 한 줄로 수명주기(`_ready`, `_physics_process`)가 정해져, AI가 단일 파일 컨텍스트만으로 동작을 파악·수정하기 쉽습니다 [문서·추론].
- **텍스트 씬(`.tscn`)과 `@export`의 투명한 연결**: `.tscn`은 INI 유사 텍스트 포맷이며, 스크립트의 `@export` 변수 오버라이드가 노드 블록에 평문 키-값으로 그대로 적힙니다 [문서].
  바이너리(`.uasset`)나 긴 GUID YAML(`.unity`)과 달리 AI가 씬과 스크립트를 함께 읽고 직접 고칠 수 있습니다 [추론].
- **컴파일 없는 빠른 피드백 루프**: 수정 직후 헤드리스 실행이나 문법 검사로 에러를 확인할 수 있어 에이전트의 작성 → 검증 → 수정 주기가 짧습니다 [문서·추론].

### 1.2 AI가 Godot에서 겪는 구조적 한계

- **버전 혼동**: 학습 데이터에 Godot 3.x와 4.x 코드가 섞여 `KinematicBody`/`CharacterBody`, `yield`/`await`, `move_and_slide()` 시그니처 혼동이 잦습니다 [추론].
- **런타임에야 드러나는 결함**: 동적 타이핑(기본값)과 문자열 노드 경로(`$UI/HealthBar`)를 쓰면 오타가 정적 분석에서 걸러지지 않고 실행 시점에 실패합니다 [문서·추론].
  Godot 3.1+의 선택적 정적 타이핑(`var x: int`, `:=`, `Array[Node2D]`)을 강제해야 완화됩니다 [문서].
- **숨은 실행 순서와 상태 분산**: 노드별 스크립트·시그널 콜백·노드 내부 필드에 상태가 흩어져 있어, 결정적 리플레이·되감기·서버 권위 멀티플레이 동기화에는 불리합니다 [추론].
- **네이티브 에이전트 제어 평면 부재**: 실행 중 월드를 스키마 검증된 JSON-RPC/MCP로 조회·패치·시뮬레이션 스텝 제어하는 표준 계층이 엔진에 기본 내장되어 있지 않습니다 [추론].

---

## 2. PlanaEngine 현 상태 진단

### 2.1 이미 Godot보다 유리한 지점 [소스]

- **간결한 텍스트 데이터**: `SceneSerializer::ToFileForm`은 기본값 필드를 생략하고, 이름에서 UUID를 유도하며, 같은 파일 안 엔티티 참조는 이름으로 기록합니다([ARCHITECTURE.md](../ARCHITECTURE.md) 3.3).
  UI(`.ui.json`), 애니메이션 그래프(`.animgraph.json`), 파티클(`.particle.json`), 행동 머신(`.behavior.json`), 플레이테스트(`.playtest.json`)까지 JSON 한 형식으로 통일돼 있습니다.
- **단일 리플렉션 원천 (`core::TypeDescriptor`)**: [Reflection.h](https://github.com/Plana-Engine/PlanaEngine/blob/9fa5497fee848e17f37e7030a04ff395f4e4d24b/engine/core/include/plana/core/Reflection.h)의 `TypeBuilder<T>` 한 곳에서 직렬화, `PatchFromJson` 트랜잭션, `BuildJsonSchema()`, Editor Inspector, MCP 스키마 검증, 세이브/Fast Restart가 모두 파생됩니다.
- **구조적 안전망과 폐쇄 루프**: `GameWorld<Reads, Writes, Sends>`, `WriteKey`, `AssetPath` 타입 구분, Headless 결정적 틱, `plana::agent` MCP 도구(`world_query`, `entity_patch`, `sim_step`, `playtest_run`, `capture_restore`)가 이미 엔진 코어에 있습니다.

### 2.2 남은 병목 두 가지 [소스]

1. **씬·프리팹 데이터의 반복과 변형 비용**
   - [first_person_sample.scene.json](../../samples/first_person_sample/content/scenes/first_person_sample.scene.json)에서는 재질 색만 다른 벽돌을 놓기 위해 `wall_block.prefab.json`과 `wall_block_2.prefab.json`을 별도 프리팹으로 나눠 씁니다.
   - [STAGE2_EDIT_PAIN_POINTS.md](STAGE2_EDIT_PAIN_POINTS.md) 1.4·2.1이 지적했듯, 인스턴스 오버라이드와 반복 배치 명령이 없으면 소품 변형이 많은 Stage 3~5 레벨에서 씬·프리팹 파일 수가 빠르게 불어납니다.
2. **소규모 이벤트성 게임플레이의 C++ 반복 비용**
   - [Doors.cpp](https://github.com/Plana-Engine/PlanaEngine/blob/9fa5497fee848e17f37e7030a04ff395f4e4d24b/games/horror_sample/src/Doors.cpp)는 구조가 매우 깔끔하지만, 문 하나를 구현하기 위해 헤더(`Doors.h`), 소스(`Doors.cpp`, 114줄), `TypeBuilder` 등록, 모듈 등록(`HorrorSampleModule.cpp`), 증분 컴파일·링크가 모두 필요합니다.
   - Stage 2~3 규모의 고정 게임 규칙은 C++ + Fast Restart로 충분하지만, Stage 5 오픈월드에서 퀘스트·퍼즐·레벨 이벤트·보스 기믹이 수십~수백 개로 늘어나면 증분 링크와 보일러플레이트가 에이전트의 반복 속도를 끌어내릴 가능성이 큽니다 [추론].

---

## 3. 축 1: AI 친화적 씬·프리팹·데이터 구조 개선안

### 3.1 프리팹 인스턴스 오버라이드: "정렬된 맵 + 이름 우선 표기" [추론]

[PREFAB_SCENE_FORMAT_COMPARISON.md](PREFAB_SCENE_FORMAT_COMPARISON.md) 3.7은 오버라이드를 정렬된 맵(`대상 → 컴포넌트 → 필드`)으로 두고 내부 키를 프리팹 로컬 UUID 경로로 제안했습니다.
여기에 현재 `SceneSerializer::ToFileForm`의 **이름 우선 규칙**([ARCHITECTURE.md](../ARCHITECTURE.md) 3.3)을 일관되게 적용하면 AI의 읽기·편집 정확도가 더 높아집니다.

- **루트 엔티티 오버라이드 단축**: 인스턴스 루트 자신의 컴포넌트 필드를 덮어쓸 때는 별도 자식 경로 없이 루트 `components` 또는 `overrides` 최상위에 바로 적습니다.
- **자식 엔티티는 이름 경로 우선, 충돌·리네임 시에만 UUID 폴백**: 프리팹 내부에서 유일한 이름을 가진 자식은 `"LampHead"`처럼 이름으로 가리키고, 저장·로드 시 런타임은 로컬 UUID로 정규화합니다.
  AI가 36자리 UUID를 복사하다 오타를 내는 경로를 원천 차단합니다.
- **고아 오버라이드 정적 검증**: 원본 프리팹에서 컴포넌트나 필드가 사라지면 씬 로드/CTest 가드레일이 즉시 실패와 경로를 보고해, Godot/Unity처럼 조용히 무시되거나 파일에 찌꺼기가 남지 않게 합니다.

```json
{
  "name": "WallBlock1_2",
  "components": {
    "Prefab": { "path": "game://prefabs/first_person_sample/wall_block.prefab.json" },
    "Transform": { "position": [0.75, 0.25, -10.0], "scale": [0.5, 0.5, 0.5] }
  },
  "overrides": {
    "MaterialOverride": { "material": "game://materials/wall_blue.material.json" }
  }
}
```

### 3.2 선언적 데이터(JSON)의 상한선 [추론]

- **JSON에 둘 것**: 상태 목록, 파라미터, 전이 조건 표, 타이밍·곡선, UI 레이아웃·바인딩(`.animgraph.json`, `.behavior.json`, `.ui.json`, `.particle.json`, `.soundcue.json`).
- **JSON에 두지 않을 것**: 임의 수식 문자열, 중첩 조건문(`if`/`and`/`or` 트리), 변수 대입, 루프.
  JSON으로 프로그래밍 언어를 흉내 내기 시작하면 타입 검사·디버깅·리팩터링이 모두 나빠지고 AI도 실수가 급증합니다.
  (파티클 시스템에서 노드 그래프·식 언어를 제외한 [PARTICLE_SYSTEM_SURVEY.md](PARTICLE_SYSTEM_SURVEY.md) 결정과 같은 방향입니다.)

### 3.3 반복·패턴 배치는 포맷이 아니라 공유 명령으로 [추론]

- 씬 파일 자체에 배열 생성 문법이나 프로시저럴 노드를 넣지 않습니다.
  씬 파일은 언제나 **평탄한 결과 데이터**로 남아야 Diff, Inspector, `entity_patch` 대칭(`shared-editor-commands`)이 깨지지 않습니다.
- 대신 `entity_spawn_batch`(격자·원형·경로 배치)나 `prefab_create`의 들어오는 링크 리포트([STAGE2_EDIT_PAIN_POINTS.md](STAGE2_EDIT_PAIN_POINTS.md) 2.2)를 에이전트/에디터 공유 명령으로 제공하면, AI는 한 번의 명령으로 배치하고 씬 파일은 단순하게 유지됩니다.

---

## 4. 축 2: AI 친화적 스크립팅 계층 검토

### 4.1 언어 후보 비교

AI 친화적 스크립팅의 핵심 기준은 **(1) LLM의 사전 학습 숙련도, (2) 실행 전 정적 타입 검사, (3) C++23 임베딩 및 결정적 샌드박스, (4) 재컴파일 없는 0초 반복** 네 가지입니다 [추론].

| 후보 | LLM 숙련도 | 정적 타입 검사 | C++ 임베딩 · 샌드박스 | 결정성 제어 | Plana 적합도 [추론] |
| --- | --- | --- | --- | --- | --- |
| **Luau** | 높음(Lua/Roblox 생태계) | **내장**(`--!strict`, `luau-analyze`) [문서] | **최상**(C++ 정적 링크, `io`/`os` 제거된 기본 샌드박스, 명령 수 제한) [문서] | **높음**(호스트가 시간·난수 완전 통제) | **1순위** |
| **TypeScript** (QuickJS/WASM) | **최상** | **최상**(`tsc --noEmit`) | 중간(트랜스파일/번들러 파이프라인 또는 WASM 경계 필요) | 높음(WASM은 완전 격리) | **2순위** (파이프라인 비용 큼) |
| **순수 Lua 5.4** | 높음 | 없음(외부 LSP 의존) | 최상 | 높음 | 비추천(런타임 오타 취약) |
| **C# (.NET / Mono)** | 최상 | 최상 | 무거움(런타임 배포·GC·ABI·AOT 복잡) | 까다로움 | 비추천(엔진 철학과 충돌) |
| **커스텀 DSL** | **최하**(학습 데이터 없음) | 직접 구현 필요 | 자유 | 높음 | **금지**(AI 정확도 급락) |

### 4.2 Plana ECS 불변식을 지키는 결합 모델: "노드 스크립트"가 아닌 "샌드박스 ECS 시스템" [추론]

Godot처럼 엔티티/노드마다 스크립트를 붙이고 콜백으로 서로 호출하는 구조는 Plana의 `WriteKey`, 고정 틱 순서, 되감기·리플레이, 멀티플레이 원칙을 깨뜨립니다.
Plana에 스크립팅을 넣는다면 **C++ 시스템과 정확히 같은 규칙을 따르는 샌드박스 시스템**이어야 합니다.

1. **선언적 권한 (`Reads` / `Writes` / `Sends`)**: 스크립트 모듈은 자신이 읽고 쓰는 컴포넌트·메시지·요청과 실행 단계(`Stage`, `After`/`Before`, `InState`)를 파일 상단에 선언합니다.
   `WriteKey`가 붙은 엔진 런타임 컴포넌트는 읽기만 허용하고, 쓰기 시도는 정적 타입 검사와 로드 시점 검증에서 이중 차단합니다.
2. **스크립트 VM 안에 영속 상태 금지**: 스크립트 전역 변수·클로저에 게임 상태를 보관하지 않고, 모든 영속 상태는 리플렉션된 컴포넌트(또는 게임 데이터 컴포넌트)와 `GameResource`에만 둡니다.
   이렇게 하면 **세이브, 되감기, 리플레이, Fast Restart, 스크립트 핫 리로드**가 VM 상태를 직렬화하지 않고도 C++ 시스템과 100% 동일하게 동작합니다.
3. **콜백 없는 메시지/요청 통신**: 스크립트는 `World.ReadMessages(...)`로 이번 틱 사건을 읽고, `World.SendRequest(...)`·`World.WriteMessage(...)`로만 엔진과 다른 시스템에 명령합니다.
4. **결정적 시간·난수·실행 예산**: 스크립트 샌드박스에는 OS 시계·파일·네트워크·기본 난수를 노출하지 않고, `World.FixedTime()`과 `World.TickRandom()`만 제공합니다.
   무한 루프는 Luau 명령 수 제한(interrupt hook)으로 틱 안에서 안전하게 중단하고 오류를 보고합니다 [문서·추론].

### 4.3 Plana만의 결정적 무기: `core::TypeDescriptor` → 타입 스텁 자동 생성 [추론]

PlanaEngine은 이미 모든 컴포넌트·요청·메시지·튜닝을 [Reflection.h](https://github.com/Plana-Engine/PlanaEngine/blob/9fa5497fee848e17f37e7030a04ff395f4e4d24b/engine/core/include/plana/core/Reflection.h)의 `core::TypeDescriptor`로 등록합니다 [소스].
이를 스크립트 계층의 단일 원천(SSOT)으로 삼으면 Godot에도 없는 장점이 생깁니다.

1. **수동 바인딩 제거**: 스크립트 VM은 `TypeDescriptor`의 `ReadJson`/필드 접근자와 `SendRequest`/`WriteMessage` 레지스트리를 통해 엔진 데이터에 접근합니다.
2. **타입 정의 파일 자동 생성**: 빌드 시(또는 CLI/MCP 명령으로) 현재 게임에 등록된 모든 컴포넌트·필드·`ReadOnly` 여부·`EnumEntry`·`OneOf`·설명 문자열을 `scratch/types/plana.d.luau`(또는 `.d.ts`)로 내보냅니다.
3. **0.1초 정적 검증 루프**: AI가 스크립트를 수정하면 `luau-analyze --strict`가 **컴파일·링크 없이 0.1초 만에** 존재하지 않는 컴포넌트, 오타 난 필드, `ReadOnly` 컴포넌트 쓰기, 잘못된 `AssetPath` 종류를 잡아냅니다.
   통과한 스크립트만 프레임 경계에서 핫 리로드합니다(현재 셰이더 핫 리로드의 "전체 성공 시에만 교체" 원칙과 동일).

### 4.4 개념 비교: `Doors.cpp`를 Luau 샌드박스 시스템으로 표현한다면 [추론]

[Doors.cpp](https://github.com/Plana-Engine/PlanaEngine/blob/9fa5497fee848e17f37e7030a04ff395f4e4d24b/games/horror_sample/src/Doors.cpp)의 문 상호작용 로직을 위 모델로 옮기면 아래와 같은 형태가 됩니다(형식 예시일 뿐 확정 아님).

```lua
--!strict
-- Auto-generated types from core::TypeDescriptor
local Plana = require("@plana/generated")

return Plana.defineSystem({
    name = "horror_sample.use_doors",
    in_state = "Playing",
    stage = "PostPhysics",
    after = { "gameplay.interaction" },
    reads = { "InteractionMessage", "DoorBlocksChaserMessage", "KeyRing", "Transform" },
    writes = { "Door" },
    sends = { "MoverMoveRequest", "SoundPlayRequest", "NoiseRequest" },

    run = function(world)
        local function useDoor(user: Plana.EntityRef, target: Plana.EntityRef)
            local door = world:tryGetMut("Door", target)
            if not door then return end

            local ring = world:tryGet("KeyRing", user)
            local canOperate = door.required_key == "" or door.unlocked
                or (ring ~= nil and table.find(ring.keys, door.required_key) ~= nil)

            if canOperate then
                if door.required_key ~= "" then door.unlocked = true end
                door.open = not door.open
            end

            local sound = if not canOperate then door.locked_sound
                elseif door.open then door.open_sound
                else door.close_sound
            if sound ~= "" then
                world:sendRequest("SoundPlayRequest", { cue = sound, emitter = target })
            end

            local place = world:tryGet("Transform", target)
            if place then
                world:sendRequest("NoiseRequest", {
                    source = user, position = place.position, range_m = door.noise_range_m
                })
            end

            if canOperate then
                local yaw = if door.open then door.open_angle_deg else 0.0
                world:sendRequest("MoverMoveRequest", { mover = target, rotation_offset_deg = { 0, yaw, 0 } })
            end
        end

        for _, msg in world:readMessages("InteractionMessage") do
            useDoor(msg.interactor, msg.target)
        end
        for _, msg in world:readMessages("DoorBlocksChaserMessage") do
            useDoor(msg.chaser, msg.door)
        end
    end,
})
```

- **얻는 것**: 헤더/등록/재컴파일 없이 파일 하나로 완결, `--!strict`로 `door.open_sound`·`SoundPlayRequest` 필드 오타를 즉시 차단, 저장 직후 핫 리로드.
- **남는 숙제**: `DoorComponent` 자체(새 게임 컴포넌트 스키마)를 C++ `TypeDescriptor`에 둘지, 데이터 정의(`.component.json`)로도 선언할 수 있게 할지는 별도 결정이 필요합니다.
  컴포넌트 스키마까지 JSON/스크립트로 열지 않으면 "새 필드 하나 추가할 때 다시 C++ 빌드"가 필요하고, 반대로 열어 두면 C++ 시스템과 스크립트 시스템 사이의 타입 공유 규칙을 설계해야 합니다.

### 4.5 C++ vs 스크립트 경계 (`no-path-to-mistake`) [추론]

스크립팅을 도입하더라도 "같은 일을 두 길로 짜는" 혼란을 막으려면 역할을 명확히 가르는 편이 안전합니다.

- **C++ (`engine/*`, 게임 코어)**: 매 틱 대량 엔티티를 처리하는 핫 루프(물리·애니메이션·내비게이션·전투 판정 코어), 엔진 모듈.
- **스크립트 (`game://scripts/*.luau`)**: 메시지·이벤트 반응형 게임플레이(상호작용 기믹, 퍼즐, 퀘스트 진행, 보스 페이즈, 컷신·연출 트리거).

---

## 5. ROADMAP 대조 및 단계별 제안 [추론]

현재 [GAME_ENGINE_DESIGN_COMPARISON.md](GAME_ENGINE_DESIGN_COMPARISON.md)의 "스크립트 VM 대신 재실행 루프 강화" 방침과 [ROADMAP.md](../ROADMAP.md)의 Stage 흐름을 함께 보면, 두 축의 도입 시점은 분리하는 것이 합리적입니다.

| 시점 | 제안 항목 | 이유 |
| --- | --- | --- |
| **단기 (Stage 3 종료 재계획 / 에디터 명령 층)** | **축 1 먼저 적용**: 프리팹 인스턴스 오버라이드(정렬 맵 + 이름 우선 표기), `entity_spawn_batch`, `prefab_create` 들어오는 링크 리포트 | 이미 Stage 2~3에서 실측된 불편([STAGE2_EDIT_PAIN_POINTS.md](STAGE2_EDIT_PAIN_POINTS.md))을 직접 해소하며, 새 런타임 의존성 없이 결정성·단일 언어 원칙을 그대로 유지 |
| **중기 (Stage 4~5 착수 전 재평가)** | **축 2 판단 게이트**: C++ 증분 빌드 + Fast Restart 시간과 게임 로직 파일 수 실측 후, 오픈월드 퀘스트·이벤트 규모에서 병목이 확인되면 **Luau 샌드박스 시스템 + `TypeDescriptor` 타입 스텁 자동 생성** 도입 | 지금(Stage 3) 스크립트 VM을 넣으면 `engine/` 유지비와 이중 경계만 늘고 재사용 근거가 약함(`tuning-not-constants`); 반대로 `TypeDescriptor`와 메시지/요청 중심 설계를 지금대로 깨끗하게 유지하면 나중에 Luau를 얹을 때 엔진 구조를 뜯어고치지 않아도 됨 |

---

## 6. 확인하지 못한 것

- **Luau의 C++23 / vcpkg 빌드 통합 및 `luau-analyze` 헤드리스 속도 실측**: 공식 문서로 아키텍처와 C API는 확인했으나, 본 저장소의 `windows-debug`·`headless-debug` 프리셋에서 실제 링크 크기와 분석 시간은 측정하지 못함 [미확인].
- **Plana 현재 `games/horror_sample`의 증분 빌드 + Fast Restart 벽시계 시간**: C++ 반복 비용과 스크립트 도입 손익분기점을 수치로 비교하려면 기준 PC 실측이 필요함 [미확인].
- **데이터 정의 컴포넌트(Dynamic/JSON Component)의 Sparse-Set 통합 비용**: 스크립트 전용 컴포넌트를 런타임에 등록할 때 현재 `plana::world` 저장소와 세이브·리플레이 해시에 미치는 영향은 별도 검토가 필요함 [미확인].

---

## 7. 출처

- Godot 공식 문서: [GDScript static typing](https://docs.godotengine.org/en/stable/tutorials/scripting/gdscript/static_typing.html), [TSCN file format](https://docs.godotengine.org/en/stable/contributing/development/file_formats/tscn.html)
- Luau 공식 문서: [Luau](https://luau.org/), [Type checking](https://luau.org/typecheck), [Sandboxing](https://luau.org/sandbox)
- PlanaEngine 저장소: [ARCHITECTURE.md](../ARCHITECTURE.md), [ROADMAP.md](../ROADMAP.md), [Reflection.h](https://github.com/Plana-Engine/PlanaEngine/blob/9fa5497fee848e17f37e7030a04ff395f4e4d24b/engine/core/include/plana/core/Reflection.h), [GAME_ENGINE_DESIGN_COMPARISON.md](GAME_ENGINE_DESIGN_COMPARISON.md), [PREFAB_SCENE_FORMAT_COMPARISON.md](PREFAB_SCENE_FORMAT_COMPARISON.md), [STAGE2_EDIT_PAIN_POINTS.md](STAGE2_EDIT_PAIN_POINTS.md), [first_person_sample.scene.json](../../samples/first_person_sample/content/scenes/first_person_sample.scene.json), [Doors.cpp](https://github.com/Plana-Engine/PlanaEngine/blob/9fa5497fee848e17f37e7030a04ff395f4e4d24b/games/horror_sample/src/Doors.cpp)
