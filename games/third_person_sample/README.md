# Third Person Sample

마네킹 캐릭터로 걷고 달리고 점프하며 장애물 코스를 돌아다니는 3인칭 샘플입니다.
실행기에서 `[1] 씬 열기` > `third_person_sample`을 고르면 `plana_third_person_sample.exe`로 열립니다.

## 조작법

| 입력 | 동작 |
| --- | --- |
| `W` / `A` / `S` / `D` (또는 좌스틱) | 카메라 기준 이동 |
| `Left Shift` | 질주 |
| `Space` | 점프 |
| `C` | 앉기 |
| 화면 클릭 | 마우스 잠금 (다른 창으로 전환하면 풀림) |
| 마우스 이동 (또는 우스틱) | 카메라 회전 (잠금을 풀면 우클릭 드래그) |

## 코스

- 정면(-Z): 0.6m씩 높아지는 단 4개.
  단마다 점프해야 오를 수 있고, 맨 위 초록 표시가 있는 발판이 목표입니다.
- 왼쪽: 점프 없이 오르는 0.2m 계단과 20도 경사로.
- 더 왼쪽(경사로 구역): 10도·20도·30도 경사로 3개가 나란히 높이 1.5m의 같은 발판으로 이어집니다.
  Foot IK(발 디딤 IK)가 경사면에 발을 맞추는지 보는 곳으로, 한 경사로로 올라가 발판을 건너 다른 경사로로 내려오거나 경사를 옆으로 가로질러 서 볼 수 있습니다.
- 경사로 구역보다 더 왼쪽(이동 시험 구역):
  - 높이 0.3m·0.45m·0.6m 턱.
    걸어 오르는 설정값은 0.42m지만 캡슐의 둥근 바닥이 모서리를 약 0.1m 더 타고 올라서 0.45m까지는 걸어 오르고, 주황색 0.6m는 점프해야 합니다.
    캡슐 축이 턱 모서리 밖으로 0.1m보다 더 나가 있으면 공중에 걸치지 않고 바닥으로 미끄러져 내려옵니다.
  - 높이 1m·2m·3m 낙하대. 25도 경사로로 올라가 발판 끝에서 걸어 떨어지며 착지 충격 흡수를 봅니다.
  - 50도 경사로(주황색).
    걸어 오를 수 있는 한계(45도)보다 가팔라서 오르지 못하고 미끄러져 내려옵니다.
- 오른쪽: 밀 수 있는 상자 3개, 카메라가 당겨지는 낮은 아치와 긴 벽.

## 구성

- 이동·카메라·애니메이션은 엔진 기능입니다: `CharacterController`, `ThirdPersonCamera`, `AnimationGraphPlayer`(`content/animation_graphs/`).
- 캐릭터는 표준 마네킹 `content/models/ual_mannequin`(Quaternius Universal Animation Library, CC0)이고, 표준 애니메이션 뼈대 `mpfb2_human`의 클립을 휴머노이드 리타깃으로 재생합니다(ARCHITECTURE "표준 휴머노이드").
- 게임 모듈(`ThirdPersonSampleModule`)은 목표 판정만 담당하고, 에이전트는 달리는 캐릭터와 목표를 `world_query`로 읽습니다.
  목표는 콜라이더에 `Sensor`와 `CourseGoal`을 붙인 엔티티이고, 코스를 도는 캐릭터마다 `CourseRunner`가 자기 결과(완주 여부·틱·목표)를 따로 가집니다.
  판정은 물리 단계가 보고한 센서 진입 메시지(`SensorEnteredMessage`)만 읽습니다.
- 플레이어 마네킹은 프리팹 `games/third_person_sample/content/prefabs/player_mannequin.prefab.json`입니다(이동·애니메이션·발 IK 컴포넌트 값이 모두 여기에 있음).
  씬에는 프리팹 경로와 놓인 위치만 적혀 있으므로, 캐릭터 설정을 바꿀 때는 프리팹 파일을 고칩니다.
- 씬은 `games/third_person_sample/content/scenes/third_person_sample.scene.json`이며, DevTools나 에이전트 편집 명령으로 고칩니다.
- 씬에는 플레이어 캐릭터가 없고 `PlayerStart`만 있습니다.
  `PlayerStart`가 없는 씬에서는 캐릭터를 만들지 않고 플레이어는 아무것도 조종하지 않습니다.
  플레이어가 참가하면 `third_person_sample.spawn_player`가 `games/third_person_sample/content/prefabs/player_mannequin.prefab.json`을 그 자리에 만들고, 플레이어의 `Controlled`를 그 캐릭터로 정합니다.
  카메라는 `Target`이 비어 있어 0번 플레이어가 조종하는 캐릭터를 따라가므로, 다시 만들어진 캐릭터도 그대로 따라갑니다.
  캐릭터가 `FallRespawn.min_height_m`(-20 m) 아래로 떨어지면 `third_person_sample.respawn_fallen_players`이 `PlayerStart`에서 다시 만듭니다.
