# 빈 게임

바닥, 해와 하늘, 상자 하나, 1인칭 카메라만 있는 빈 3D 게임입니다.
플레이어가 참가하면 `PlayerStart` 자리에 보이지 않는 캐릭터 캡슐이 생겨 걸어 다닙니다.
`run_plana.bat template_3d`은 빌드하고 Editor로 열고, `cargo build` 뒤에 `target\debug\plana --game template_3d`를 실행하면 바로 플레이합니다.

## 조작법

| 입력 | 동작 |
| --- | --- |
| 화면 클릭 | 마우스 잠금 (다른 창으로 전환하면 풀림) |
| 마우스 이동 (또는 우스틱) | 시점 회전 |
| `W` / `A` / `S` / `D` (또는 좌스틱) | 보는 방향 기준 이동 |
| `Left Shift` | 질주 |
| `Space` | 점프 |
| `C` | 앉기 |
| `Esc` (또는 Start) | 일시정지 메뉴 |

## 구성

- 씬 `samples/template_3d/content/scenes/main.scene.json`은 프리팹 다섯 개를 놓은 것입니다(`sun_and_sky`, `ground`, `crate`, `player_camera`, `player_start` 넷).
  놓인 물체는 옆 폴더 `main.scene/`에 하나씩 파일로 있습니다.
- 상자의 색은 재질 파일 `samples/template_3d/content/materials/crate.material.json`(단색)이고, 프리팹은 `MaterialOverride`의 `material_asset_path`에 `game://materials/crate.material.json`로 적습니다.
  `tint_color`는 재질의 색에 곱해지므로 재질 없이 색만 바꿀 때 씁니다.
- 플레이어 캐릭터는 프리팹 `samples/template_3d/content/prefabs/player_character.prefab.json`(`CharacterMovement` + `CharacterMoveInput`)입니다.
  카메라(`FirstPersonCamera`)는 `target`이 비어 있어 0번 플레이어가 조종하는 캐릭터의 눈높이를 따라갑니다.
- 게임(`src/lib.rs`의 `Template3d`)은 캐릭터를 다루는 시스템 두 개를 넣습니다: 참가한 플레이어에게 캐릭터를 주는 `spawn_players`와 어느 버튼과 스틱이 무엇을 하는지 정하는 `control_characters`.
  버튼은 `InputAction`, 스틱과 마우스는 `InputAxis`에 이름을 정하고, 키는 `content/tuning/input_bindings.json`에 적습니다.
- 일시정지 메뉴(`src/pause.rs`, `src/pause_view_model.rs`, `content/ui/pause_menu.ui.json`)는 새 게임이 화면을 만들 때 따라 할 본보기입니다.
  `pause.rs`의 상태가 화면을 여닫고, `pause_view_model.rs`의 `SoundViewModel`이 보일 값을, `PauseAction`이 버튼이 하는 일을 잇고, 글은 `content/localization/ko.json`에 있습니다.
