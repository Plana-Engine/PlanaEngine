# First Person Sample

1인칭 시점으로 돌아다니며 공을 쏴서 쌓아 둔 상자를 물리로 무너뜨리는 샘플입니다.
`run_plana.bat first_person_sample`은 빌드하고 Editor로 열고, `cargo build` 뒤에 `target\debug\plana --game first_person_sample`를 실행하면 바로 플레이합니다.

3인칭 샘플과 같은 `engine://animation_graphs/humanoid_blend_space.animgraph.json`에서 이동 속도와 방향에 따라 클립을 섞고, 도약과 공중 동작을 거쳐 착지합니다.

## 조작법

| 입력 | 동작 |
| --- | --- |
| 화면 클릭 | 마우스 잠금 (커서가 사라지고 마우스로 시점 회전, 다른 창으로 전환하면 풀림) |
| 마우스 이동 (또는 우스틱) | 시점 회전 |
| 마우스 왼쪽 버튼 | 공 발사 (잠금을 거는 첫 클릭은 발사하지 않음) |
| `W` / `A` / `S` / `D` (또는 좌스틱) | 보는 방향 기준 이동 |
| `Left Shift` | 질주 |
| `Space` | 점프 |
| `C` | 앉기 |

## 멀티플레이로 해 보기

한 사람이 게임을 열고(호스트) 다른 사람이 그 주소로 접속합니다.
레벨에 `PlayerStart`가 4개 있어 네 명까지 함께 할 수 있습니다.

```
target\debug\plana --game first_person_sample --host 7777
target\debug\plana --game first_person_sample --join 192.168.0.5:7777
```

- `--host` 대신 `--server 7777`이면 창과 자기 캐릭터가 없는 전용 서버가 되고, 플레이할 사람은 모두 `--join`으로 접속합니다.
- 한 PC에서 창 두 개로 해 볼 때는 접속하는 쪽에 `--join localhost:7777 --player friend`처럼 다른 이름을 줍니다.
  이름이 없으면 같은 사람으로 보고 거절합니다.
- 다른 PC에서 접속하려면 호스트 PC의 방화벽이 그 UDP 포트를 열어 두어야 합니다.
- 상대는 마네킹으로 보입니다.
  내 몸은 내 화면에만 보이지 않고, 상대의 총은 보이지 않습니다.
- 공은 호스트가 만들고 움직입니다.
  접속한 사람의 PC는 쏠 때마다 눈의 위치와 방향(`ShotMessage`)만 알리므로, 누가 쏴도 모두 같은 상자가 무너지는 것을 봅니다.

## 레벨

평평한 바닥과, 정면(-Z) 10m에 쌓은 1.2m 상자 3개만 있는 기본 레벨입니다.

## 구성

- 이동·시점·상자 물리는 엔진 기능입니다: `CharacterMovement`, `FirstPersonCamera`(마우스 잠금 `lock_mouse`, 시점 한계·감도·화각도 이 컴포넌트 필드), `RigidBody`.
- 플레이어의 몸은 마네킹(`Body`)이고 자기 1인칭 카메라에는 보이지 않으며(`first_person_sample.hide_own_body`), 총은 캐릭터가 가집니다.
  캐릭터 프리팹 `samples/first_person_sample/content/prefabs/first_person_character.prefab.json` 안에 총(`Gun`, `ProjectileLauncher`)이 자식으로 들어 있고, 캐릭터의 `WeaponHolder`가 지금 든 무기를 가리킵니다.
  그래서 총은 캐릭터와 함께 생기고 함께 사라집니다.
- 화면에 보이는 총은 겉모습만 있는 1인칭 모델 `samples/first_person_sample/content/prefabs/first_person_gun.prefab.json`(엔진 내장 도형 부품과 총구 화염)입니다.
  `first_person_sample.show_first_person_models`가 카메라가 따라가는 캐릭터의 든 무기를 보고 그 무기의 `FirstPersonModel`을 카메라 밑에 만들며, 무기가 바뀌거나 캐릭터가 사라지면 지웁니다.
- 조준점은 상태 `PlayState::Playing`의 화면 `game://ui/crosshair.ui.json`이고, 엔진이 상태와 함께 여닫습니다.
- 게임 모듈(`FirstPersonSample`)은 공 발사기(`ProjectileLauncher`: 속도·크기·무게·수명·연사 간격·최대 개수)와 공(`Projectile`: 남은 수명, 처음 맞힌 물체)만 담당하고, 에이전트는 두 컴포넌트를 `world_query`로 읽습니다.
  플레이어가 발사를 누르면 조종하는 캐릭터가 든 무기가 그 캐릭터의 1인칭 시점 방향으로 쏩니다.
  공은 프리팹 `samples/first_person_sample/content/prefabs/projectile_ball.prefab.json`이고, 빠르게 날아도 얇은 물체를 뚫지 않도록 연속 충돌 감지(CCD)를 켠 구 강체입니다.
- 씬은 `samples/first_person_sample/content/scenes/first_person_sample.scene.json`과 놓인 물체마다 파일 하나가 있는 옆 폴더이며, Editor나 AI가 부르는 에디터 명령으로 고칩니다.
- 씬에는 플레이어 캐릭터가 없고 `PlayerStart`만 있습니다.
  `PlayerStart`가 없는 씬에서는 캐릭터를 만들지 않고 플레이어는 아무것도 조종하지 않습니다.
  플레이어가 참가하면 `first_person_sample.spawn_players`가 `samples/first_person_sample/content/prefabs/first_person_character.prefab.json`을 그 자리에 만들고, 플레이어의 `controlled`를 그 캐릭터로 정합니다.
  카메라는 `target`이 비어 있어 0번 플레이어가 조종하는 캐릭터의 눈높이를 따라갑니다.
