# Stage 3 편집·제작 불편 목록

> 기준: PlanaEngine `horror_game_stage3` (2026-12-19).
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본이고, 이 목록은 Stage 3 종료 재계획(에디터 명령·에디터 범위 확정)의 입력으로 씁니다.

## 0. 범위와 표기

Stage 3 공포 샘플(`games/horror_sample`)을 만들고 검증하며 씬·프리팹·UI·시나리오를 다루거나 실행 흐름을 맞출 때 걸린 곳을 적습니다.
각 항목은 **겪은 일**(코드·데이터 파일·실측으로 확인한 것)과 **추측**(겪은 일에서 미루어 본 것)을 나눠 적습니다.

## 1. 프리팹과 씬 배치

### 1.1 인스턴스 오버라이드가 없어 필드 하나만 다른 프리팹이 나뉨

- **겪은 일**: [STAGE2_EDIT_PAIN_POINTS.md](STAGE2_EDIT_PAIN_POINTS.md) 2.1에서 예상한 일이 호텔 1층 레벨에서 그대로 나타났습니다.
  `games/horror_sample/content/prefabs/`의 프리팹 34개 가운데 문 3종(`door`, `office_door`, `kitchen_door` — `RequiredKey`만 다름), 메모 3종(`front_desk_memo`, `manager_memo`, `kitchen_memo` — `Memo` 키만 다름), 열쇠 2종(`office_key`, `access_card` — `Key` 키만 다름), 잔향 구역 3종(`reverb_corridor`, `reverb_room`, `reverb_tiled` — 잔향 프리셋만 다름)이 컴포넌트 필드 하나만 바꾸려고 별도 `.prefab.json` 파일로 나뉘었습니다.
- **추측**: 소품·상호작용 물체가 수십 종류로 늘어나는 다음 Stage에서는 공통 모양(콜라이더 크기, 사운드 큐)을 고칠 때 나뉜 프리팹 파일을 모두 함께 고쳐야 합니다.
- **다룰 곳**: ROADMAP 프리팹의 인스턴스 오버라이드 후보(다음 Stage 레벨 제작에서 분화가 더 커질 때 착수).

### 1.2 실내 방·복도 배치를 숫자 좌표 계산으로만 맞춤

- **겪은 일**: 36 × 20 m 호텔 1층(방 11개, 순환 복도, 문 경첩 위치, 옷장 4개, 잔향 상자, 순찰 지점)을 모두 `horror_sample.scene.json`의 좌표 숫자와 에이전트 `entity_*` 명령만으로 맞췄습니다.
  뷰포트 클릭 피킹, 이동·회전·크기 기즈모, 스냅, Content Browser에서 뷰포트로 프리팹 끌어다 놓기가 아직 없어 사람이 눈으로 보며 틈새나 경첩 축을 맞추기 어렵습니다.
- **다룰 곳**: ROADMAP 에디터의 뷰어 카메라·피킹·기즈모·스냅·프리팹 끌어다 놓기.

### 1.3 에이전트 편집·확인 도구 두 가지가 빠져 있음

- **겪은 일**: 기존 엔티티에 컴포넌트를 붙이거나 떼는 전용 명령(`component_add`·`component_remove`)과, 활성 카메라를 옮기지 않고 원하는 위치·방향에서 바로 찍는 `render_capture` 카메라 지정 인자가 아직 없습니다.
  방 구석 조명이나 문 틈을 확인할 때 장면 카메라나 임시 시점을 거쳐야 했습니다.
- **다룰 곳**: ROADMAP 에디터의 에이전트 명령 완비(`component_add`·`component_remove`, 시점 지정 `render_capture`).

## 2. 에디터 구조와 실행 제어

### 2.1 Editor UI 이전은 끝났으나 공유 명령 층과 편집/플레이 분리가 남음

- **겪은 일**: Stage 3 기간에 Editor 패널 전체(메뉴 바, Hierarchy, Viewport, Inspector, Tuning, Diagnostics, Performance, Content Browser, AI Chat)를 `plana::ui`로 옮기고 Dear ImGui를 제거했습니다(#861~#866, #878).
  그러나 편집과 플레이가 같은 실행 중 월드를 그대로 쓰고 있어 Play 중 움직이거나 스폰된 상태와 편집 변경이 한 월드에 섞이며, 사람과 AI가 하나의 `UndoStack`(`EditSource` 포함)으로 시간 역순 되돌리기를 공유하는 `EditorCommand` 층이 아직 없습니다.
  `tools/editor/src/EditorApp.cpp`도 여러 책임을 한 파일에 담고 있습니다.
- **다룰 곳**: ROADMAP 에디터 명령 & 되돌리기(통일 `EditorCommand` 등록부, `UndoStack`, 틱 스냅샷 & 리와인드, Play/Stop 월드 분리) 및 `EditorApp.cpp` 책임별 분리.

## 3. 시뮬레이션 재시작과 내비게이션 쿠킹

### 3.1 다회차 실행·재로드 시 흐름 상태와 내비게이션 타일 빌드 비용

- **겪은 일**: `scene_load`는 방 이동 시 게임 흐름 상태를 유지하도록 설계되어 있어, 한 프로세스에서 시나리오를 여러 번 연속 실행(Soak Test)할 때 끝 상태(`Escaped`)가 다음 판 첫 틱에 남아 시작 화면으로 돌아가지 않던 문제를 `engine_state`(`initial_game_state`)와 `playtest_run`의 초기 상태 전이 요청으로 해소했습니다.
  또한 쿠킹된 내비게이션 타일 파일이 없는 씬은 `scene_load`마다 첫 틱에 정적 콜라이더에서 타일을 다시 빌드하므로, 헤드리스 3회 연속 플레이테스트 벽시계 시간의 상당 부분이 타일 재빌드에 쓰였습니다(`navigation_bake` 수동 실행 경로는 #882에서 마련됨).
- **추측**: 레벨이 커지는 오픈월드·멀티 레벨에서는 쿠커나 패키징 단계가 씬의 정적 내비게이션 타일을 함께 구워 두면 시작·재로드 지연을 줄일 수 있습니다.
- **다룰 곳**: 오프라인 쿠킹 파이프라인 연동 후보(오픈월드 스트리밍 단계에서 함께 판단).

## 4. 요약: Stage 3 종료 재계획 반영 항목

| 구분 | 근거 | 반영 위치 |
| --- | --- | --- |
| Editor `plana::ui` 이전·Dear ImGui 제거 완료 반영 | 2.1 | ROADMAP 에디터 절(`들어간 것`으로 이동) |
| 통일 `EditorCommand`·`EditSource`·`UndoStack`·Play/Stop 분리 우선 착수 | 2.1 | ROADMAP 에디터 명령 & 되돌리기 (다음 즉시 실행) |
| `component_add`/`remove`·시점 지정 `render_capture`를 기즈모보다 먼저 구현 | 1.3 | ROADMAP 에디터 절 순서 유지 |
| 뷰포트 피킹·기즈모·스냅·프리팹 끌어다 놓기 | 1.2 | ROADMAP 에디터 절 |
| 프리팹 인스턴스 오버라이드 | 1.1 | ROADMAP 프리팹 후보 유지(다음 Stage에서 재판단) |
