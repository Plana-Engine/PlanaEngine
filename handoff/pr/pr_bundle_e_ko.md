<!-- claude-projects-attribution: {"github_login":"Woogl"} -->
_Requested by **Woogle** · [project thread](https://claude.ai/code/project/chan_01NPcudNTZiWwru4KwfQUogb?thread=cmsg_01NPcudNTZiWwru4KwfQUogbF49rRAqgUZ9pHWWH8UK2ET)_

골목 끝에서 옆을 보면 길이 14 m에서 끊기고 하늘 사진의 들판이 보이던 것을 고칩니다. 길이 21 m까지 이어지고, 양옆과 끝에 집이 서 있습니다. 골목 장면을 만드는 스크립트만 바뀌고 엔진은 그대로입니다.

전후 그림: [옆길](https://claude.ai/artifact/H8q4T2hNct5f8d18VyVNRF#g28) (비공개 페이지)

## 바뀌는 것

- 길마다 집을 여섯 채 더 세웁니다. 이미 쓰던 벽, 창, 문 조각이며 새로 받는 파일은 없습니다.
- 길마다 벽등을 하나 더 답니다.
- 옆길에 3 m 간격의 성긴 GI 볼륨을 둡니다. 전에는 골목의 볼륨이 끝나는 곳에서 벽 색이 세로로 갈라져 보였습니다.

## 측정

RTX 5080, 1920×1080, 반사까지 모두 켠 골목입니다. 골목 안을 보는 화면은 0.10~0.17 ms 늘고, 밤에 가장 비싼 화면은 5.5 ms입니다. 옆길을 보는 화면은 0.6~0.8 ms 늘어 밤에 3.9 ms입니다.

## 알려진 한계

낮에 골목 안에서 보면 길 끝의 집이 조금 어두워집니다. 새 집들이 옆에서 들어오던 하늘빛을 막기 때문입니다. 옆길에는 소품이 거의 없습니다.

## 확인 사항

- **테스트:** @COUNT@개가 software GPU(Lavapipe)에서 모두 통과했습니다. 장면의 모습은 그림으로 확인했고, 이를 지키는 새 테스트는 없습니다.
- **기준 이미지:** 바뀌지 않습니다.
- **나중에 쓰는 곳:** 엔진 기능이 아니라 화질을 견주는 기준 장면입니다.
- **새 예외나 두 번째 경로:** 없음.
- **느슨해진 검사:** 없음.

🤖 Generated with [Claude Code](https://claude.com/claude-code)
