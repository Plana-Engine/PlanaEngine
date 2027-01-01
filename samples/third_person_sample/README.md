# Third Person Sample

마네킹 캐릭터로 걷고 달리고 점프하는 3인칭 샘플입니다.
`run_plana.bat third_person_sample`은 빌드하고 Editor로 열고, `cargo build` 뒤에 `target\debug\plana --game third_person_sample`를 실행하면 바로 플레이합니다.

## 조작법

| 입력 | 동작 |
| --- | --- |
| `W` / `A` / `S` / `D` (또는 좌스틱) | 카메라 기준 이동 |
| `Left Shift` | 질주 |
| `Space` | 점프 |
| `C` | 앉기 |
| 화면 클릭 | 마우스 잠금 (다른 창으로 전환하면 풀림) |
| 마우스 이동 (또는 우스틱) | 카메라 회전 |

## 멀티플레이로 해 보기

한 사람이 게임을 열고(호스트) 다른 사람이 그 주소로 접속합니다.
레벨에 `PlayerStart`가 4개 있어 네 명까지 함께 할 수 있습니다.

```
target\debug\plana --game third_person_sample --host 7777
target\debug\plana --game third_person_sample --join 192.168.0.5:7777
```

- `--host` 대신 `--server 7777`이면 창과 자기 캐릭터가 없는 전용 서버가 되고, 플레이할 사람은 모두 `--join`으로 접속합니다.
- 한 PC에서 창 두 개로 해 볼 때는 접속하는 쪽에 `--join localhost:7777 --player friend`처럼 다른 이름을 줍니다.
  이름이 없으면 같은 사람으로 보고 거절합니다.
- 다른 PC에서 접속하려면 호스트 PC의 방화벽이 그 UDP 포트를 열어 두어야 합니다.
- 상자는 호스트가 움직임을 정하고, 접속한 사람도 밀 수 있습니다.

## 레벨

평평한 바닥에 다음만 있는 기본 레벨입니다.

- 정면(-Z): 점프로 오르는 0.6m·1.2m 발판 2개.
- 왼쪽: 0.2m 계단 6단과, 더 왼쪽에 같은 발판으로 이어지는 10도·20도·30도 경사로.
  Foot IK(발 디딤 IK)가 계단과 경사면에 발을 맞추는지 보는 곳입니다.
- 오른쪽: 밀 수 있는 상자 3개.

턱·낙하대·50도 경사로처럼 이동 테스트만 쓰는 지형은 레벨에 없고, 테스트가 `tests/all/course.rs`로 직접 만듭니다.

## 구성

- 이동·카메라·애니메이션은 엔진 기능입니다: `CharacterMovement`, `ThirdPersonCamera`, `AnimationGraphPlayer`(`content/animation_graphs/`).
  플레이어는 1인칭 샘플과 같은 `engine://animation_graphs/humanoid_blend_space.animgraph.json`에서 속도와 방향에 따라 이동 클립을 섞습니다.
  점프는 정지와 이동을 구분하고, 착지는 낙하 속도와 이동 속도에 맞춰 재생합니다.
- 캐릭터는 표준 마네킹 `engine/content/models/ual_mannequin`(Quaternius Universal Animation Library, CC0)이고, 표준 애니메이션 뼈대 `mpfb2_human`의 클립을 휴머노이드 리타깃으로 재생합니다(ARCHITECTURE "표준 휴머노이드").
- 게임 모듈(`ThirdPersonSample`)은 참가한 플레이어에게 캐릭터를 주고, 입력을 캐릭터 이동으로 옮기고, 떨어진 캐릭터를 다시 만드는 일만 합니다.
- 플레이어 마네킹은 프리팹 `samples/third_person_sample/content/prefabs/player_mannequin.prefab.json`입니다(이동·애니메이션·발 IK 컴포넌트 값이 모두 여기에 있음).
  씬에는 프리팹 경로와 놓인 위치만 적혀 있으므로, 캐릭터 설정을 바꿀 때는 프리팹 파일을 고칩니다.
- 씬은 `samples/third_person_sample/content/scenes/third_person_sample.scene.json`과 놓인 물체마다 파일 하나가 있는 옆 폴더이며, Editor나 AI가 부르는 에디터 명령으로 고칩니다.
- 씬에는 플레이어 캐릭터가 없고 `PlayerStart`만 있습니다.
  `PlayerStart`가 없는 씬에서는 캐릭터를 만들지 않고 플레이어는 아무것도 조종하지 않습니다.
  플레이어가 참가하면 `third_person_sample.spawn_players`가 `samples/third_person_sample/content/prefabs/player_mannequin.prefab.json`을 그 자리에 만들고, 플레이어의 `controlled`를 그 캐릭터로 정합니다.
  카메라는 `target`이 비어 있어 0번 플레이어가 조종하는 캐릭터를 따라가므로, 다시 만들어진 캐릭터도 그대로 따라갑니다.
  캐릭터가 `FallRespawn.min_height_m`(-20 m) 아래로 떨어지면 `third_person_sample.respawn_fallen_players`이 `PlayerStart`에서 다시 만듭니다.
