<!-- claude-projects-attribution: {"github_login":"Woogl"} -->
_Requested by **Woogle** · [project thread](https://claude.ai/code/project/chan_01NPcudNTZiWwru4KwfQUogb?thread=cmsg_01NPcudNTZiWwru4KwfQUogbF49rRAqgUZ9pHWWH8UK2ET)_

환경 엔티티에 `SkyAtmosphere`를 붙이면 하늘을 텍스처나 지정한 색 대신 공기의 산란으로 계산합니다. 해의 높이만 바꾸면 하늘색, 햇빛의 색과 세기, 그늘의 색, 먼 물체에 끼는 공기의 빛이 함께 바뀝니다. 붙이지 않은 씬의 하늘은 그대로입니다. 전후 화면: https://claude.ai/artifact/6VUYf5gwBxuujVgKD8UCj5

## 바뀐 점

- **`SkyAtmosphereComponent`**: `HazeScale`(0~50, 기본 1), `GroundHeightM`. 이때 방향광의 조도는 대기 밖의 값(약 128000 lux)이고, `Environment`에서는 `GroundColor`만 씁니다.
- **하늘 계산**: 표준적인 방법(Hillaire 2020)으로, 투과율·다중 산란·하늘·먼 공기를 작은 표 네 개에 미리 계산합니다. 안개, 파티클, 반투명 표면에도 같은 공기가 들어갑니다.
- **하늘빛 갱신**: 하늘이 바뀌면 IBL을 7프레임에 나눠 다시 만들고 완성된 뒤 바꿔 끼웁니다. 첫 프레임과 카메라 컷에서만 한 번에 만듭니다. 기존 하늘도 이 한 가지 방법을 씁니다.
- **편집기**: Env. Mixer에 "실제 대기 하늘" 항목을 추가했습니다.

## 함께 고친 기존 버그

- 화면 맨 아래 픽셀의 노멀을 화면 밖에서 읽어 어두운 줄이 생기던 문제. 기존 씬에서도 맨 아랫줄이 조금 밝아집니다.
- 레이 트레이싱 구조의 임시 메모리를 만들기와 고치기 중 큰 쪽에 맞추지 않아 모자랄 수 있던 문제.

## 비용 (RTX 5080, 1920x1080, Release)

- 하늘을 켠 열린 들판: 0.694 → 0.769 ms.
- 해나 공기가 바뀌는 동안: 프레임마다 약 0.07 ms 더.
- 엔진 코드: 999줄 추가, 136줄 삭제.

## 아직 없는 것

달, 별, 흐린 날씨, 구름. 해가 완전히 지면 하늘이 검어집니다. 구름은 날씨 작업의 값이 정해진 뒤 따로 넣습니다.

## 테스트

- `tests/render/TestSkyAtmosphere.cpp` 추가: 해가 낮을수록 약해지고 붉어지는 빛, 정오·노을·밤의 하늘, 해가 움직일 때의 갱신.
- @SUITES@
- 해가 지는 영상 180프레임과 골목을 걷는 영상에서 새로 생긴 깜빡임이 없는 것을 확인했습니다.

**나중에 쓰는 곳**: ROADMAP의 "시간대와 날씨".
**새 예외나 두 번째 경로**: 안개가 받는 하늘빛이 두 갈래입니다. `SkyAtmosphere`가 있으면 IBL에서, 없으면 지금처럼 지정한 색에서 옵니다. 하나로 합치면 기존 안개 씬의 화면이 바뀌어서 따로 여쭙겠습니다.
**느슨해진 검사**: 없습니다. 다만 기존 테스트 하나의 기대값이 바뀝니다. `plana::editor Env. Mixer opens a group of fields with its row`는 목록에 버튼이 하나 늘어, 누르는 줄 번호가 3과 4에서 4와 5로 바뀝니다. 확인하는 내용은 같습니다. 기준 이미지와 허용 오차는 바꾸지 않았습니다.

🤖 Generated with [Claude Code](https://claude.com/claude-code)
