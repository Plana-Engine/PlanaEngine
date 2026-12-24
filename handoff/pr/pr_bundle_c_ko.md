<!-- claude-projects-attribution: {"github_login":"Woogl"} -->
_Requested by **Woogle** · [project thread](https://claude.ai/code/project/chan_01NPcudNTZiWwru4KwfQUogb?thread=cmsg_01NPcudNTZiWwru4KwfQUogbF49rRAqgUZ9pHWWH8UK2ET)_

골목 장면의 회벽과 건물에 물때가 생깁니다. 3 m짜리 텍스처가 그대로 반복되어 새 건물처럼 밋밋하던 벽이 오래된 벽으로 보입니다. 창문 안쪽에는 실제 방이 생깁니다. 이 골목 장면만 바뀝니다.

비교 이미지: [골목의 물때](https://claude.ai/artifact/H8q4T2hNct5f8d18VyVNRF) (비공개 페이지)

## 화면에서 달라지는 것

- 창턱 아래, 처마 밑, 배관 이음매, 벽 밑처럼 실제로 물이 흐르는 자리에 물때가 있습니다.
- 넓은 벽에 옅은 색 변화가 있어 텍스처의 반복이 덜 보입니다.
- 창문 안쪽이 회색 판 대신 커튼이 달린 방으로 보입니다. 웅덩이에 비친 창문에도 방이 보입니다.

## 방법

- 물때의 자리는 손으로 붙이지 않고 건물 모델의 모양에서 계산합니다. `scripts/content/fetch_city_alley.py`가 데칼 81개를 놓습니다.
- 넓은 색 변화는 재질 라이브러리(#1086)의 레이어 재질을 씁니다.
- 얼룩의 노이즈 텍스처는 압축하지 않습니다. BC7로 압축하면 4×4 픽셀 블록의 경계가 네모난 얼룩으로 보입니다.
- 창문 88곳 뒤에 깊이 2.6 m의 방을 놓습니다(`scripts/content/city_alley_kit.py`). 전에는 평평한 그림판이 한 장씩 있어서, 비스듬히 보면 건물 속 회색 상자가 보였습니다. 방은 태양 그림자를 만들지 않습니다. 건물이 이미 해를 가리므로 화면은 같고 GPU 시간이 절약됩니다.

## 측정

GPU 시간은 골목 밤의 넓은 화면에서 약 0.22 ms 늘어납니다(RTX 5080, 1920×1080). 물때가 약 0.12 ms, 창문 속 방이 약 0.1 ms입니다. 이것까지 모두 넣은 화면은 낮 3.3 ms, 밤 5.1 ms입니다.

## 알려진 한계

방의 모양은 커튼이 다른 두 가지뿐이고, 안쪽 벽의 그림은 모두 같습니다.

## 확인 사항

- **테스트:** @COUNT@개가 software GPU(Lavapipe)에서 모두 통과했습니다. 엔진 코드는 바뀌지 않습니다.
- **기준 이미지:** @GOLDENS@
- **나중에 쓰는 곳:** 그래픽을 비교하는 기준 장면입니다. 물때를 놓는 방법은 도시가 나오는 다른 장면에도 쓸 수 있습니다.
- **새 예외나 두 번째 경로:** 없음.
- **느슨해진 검사:** 없음.

🤖 Generated with [Claude Code](https://claude.com/claude-code)
