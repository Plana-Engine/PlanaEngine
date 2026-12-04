# Third Person Sample

마네킹 캐릭터로 걷고 달리고 점프하며 장애물 코스를 돌아다니는 3인칭 샘플입니다. 실행기에서 `[1] 씬 열기` > `third_person_sample`을 고르면 `plana_third_person_sample.exe`로 열립니다.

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

- 정면(+Z): 0.6m씩 높아지는 단 4개. 단마다 점프해야 오를 수 있고, 맨 위 초록 표시가 있는 발판이 목표입니다.
- 왼쪽: 점프 없이 오르는 0.2m 계단과 20도 경사로.
- 더 왼쪽(경사로 구역): 10도·20도·30도 경사로 3개가 나란히 높이 1.5m의 같은 발판으로 이어집니다. Foot IK(발 디딤 IK)가 경사면에 발을 맞추는지 보는 곳으로, 한 경사로로 올라가 발판을 건너 다른 경사로로 내려오거나 경사를 옆으로 가로질러 서 볼 수 있습니다.
- 오른쪽: 밀 수 있는 상자 3개, 카메라가 당겨지는 낮은 아치와 긴 벽.

## 구성

- 이동·카메라·애니메이션은 엔진 기능입니다: `CharacterController`, `ThirdPersonCamera`, `Animator`(`content/config/humanoid_locomotion.animgraph.json`).
- 캐릭터는 표준 마네킹 `content/models/ual_mannequin`(Quaternius Universal Animation Library, CC0)이고, 표준 애니메이션 뼈대 `mpfb2_human`의 클립을 휴머노이드 리타깃으로 재생합니다(ARCHITECTURE "표준 휴머노이드").
- 게임 모듈(`ThirdPersonSampleModule`)은 목표 판정과 에이전트용 상태(`subsystem.inspect game`)만 담당합니다. 목표는 트리거 콜라이더에 `CourseGoal`을 붙인 엔티티이고, 코스를 도는 캐릭터마다 `CourseRunner`가 자기 결과(완주 여부·틱·목표)를 따로 가집니다. 판정은 물리 단계가 보고한 트리거 진입 이벤트만 읽습니다.
- 씬은 `scripts/build_third_person_sample_scene.py`로 다시 만듭니다. 씬 파일을 직접 고치지 말고 스크립트를 고친 뒤 실행하세요.
