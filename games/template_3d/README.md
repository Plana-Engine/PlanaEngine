# 빈 게임

바닥, 해와 하늘, 상자 하나, 1인칭 카메라만 있는 빈 3D 게임입니다.
플레이어가 참가하면 `PlayerStart` 자리에 보이지 않는 캐릭터 캡슐이 생겨 걸어 다닙니다.
실행기에서 `[1] 씬 열기` > `template_3d`를 고르면 Editor로 열리고, `cargo build` 뒤에 `target\debug\plana --game template_3d`를 실행하면 바로 플레이합니다.

## 조작법

| 입력 | 동작 |
| --- | --- |
| 화면 클릭 | 마우스 잠금 (다른 창으로 전환하면 풀림) |
| 마우스 이동 (또는 우스틱) | 시점 회전 |
| `W` / `A` / `S` / `D` (또는 좌스틱) | 보는 방향 기준 이동 |
| `Left Shift` | 질주 |
| `Space` | 점프 |
| `C` | 앉기 |

## 구성

- 씬 `games/template_3d/content/scenes/main.scene.json`은 프리팹 인스턴스 다섯 개(`sun_and_sky`, `ground`, `crate`, `player_camera`, `player_start`)입니다.
- 상자의 색은 재질 파일 `games/template_3d/content/materials/crate.material.json`(단색)이고, 프리팹은 `MaterialOverride`의 `MaterialAssetPath`에 `game://materials/crate.material.json`로 적습니다.
  `TintColor`는 재질의 색에 곱해지므로 재질 없이 색만 바꿀 때 씁니다.
- 플레이어 캐릭터는 프리팹 `games/template_3d/content/prefabs/player_character.prefab.json`(`CharacterController` + `CharacterMoveInput`)입니다.
  카메라(`FirstPersonCamera`)는 `Target`이 비어 있어 0번 플레이어가 조종하는 캐릭터의 눈높이를 따라갑니다.
- 게임(`src/lib.rs`의 `Template3d`)은 시스템 두 개만 넣습니다: 참가한 플레이어에게 캐릭터를 주는 `spawn_players`와 입력을 캐릭터 이동으로 옮기는 엔진의 `apply_player_character_input`.
