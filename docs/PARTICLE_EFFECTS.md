# 파티클 이펙트 만들기: 말·참고 이미지에서 `.particle.json`까지

사람이 말로 설명하거나 참고 이미지·영상을 주면, AI 에이전트가 이 순서로 이펙트를 만들고 고칩니다.
결과는 항상 미리보기 영상으로 확인하고, 사람은 후보 중에서 고르기만 합니다.

## 순서

1. **목표 정리**: 요청에서 모양(불, 연기, 마법진…), 크기(미터), 길이(초), 반복 여부(계속 / 한 번 터짐), 색, 밤·낮 어디에 놓일지를 한 줄씩 적습니다.
   참고 영상이 있으면 `ffmpeg -i ref.mp4 -vf fps=2,scale=480:-2,tile=4x2 -frames:v 1 scratch/fx/ref_sheet.jpg`로 정지 컷을 뽑아 직접 봅니다.
2. **초안 작성**: 가장 비슷한 `content/particles/showcase/*.particle.json`을 복사해 `scratch/fx/<이름>_a.particle.json`에서 고칩니다.
   키와 범위의 원본은 파서(`engine/particles/src/ParticleEffect.cpp`)이고, 텍스처는 `content/particles/textures/`의 PNG를 직접 봅니다.
   초안은 `content/`에 두지 않습니다(채택된 것만 옮깁니다).
3. **미리보기**: `python scripts/capture/particle_preview.py scratch/fx/<이름>_a.particle.json --name <이름> [--reference ref.mp4] [--stage day]`
   빛나는 효과는 밤 무대(기본), 연기·먼지처럼 알파로 덮는 효과는 `--stage day`에서 봅니다.
   열기 왜곡처럼 뒤를 비트는 효과는 `--backdrop`(뒤에 체크무늬 벽)을 붙입니다.
   크기가 화면에 맞지 않으면 이펙트가 아니라 카메라(`--distance`, `--target-height`)를 바꿉니다.
4. **확인과 수정**: `scratch/particle_preview/<이름>/sheet.jpg`(시간 순 8장)를 보고 참고와 다른 점을 적은 뒤 고칩니다.
   한 번에 한두 가지(속도, 크기 곡선, 색 그라데이션, 개수)만 바꾸고 다시 찍습니다.
   로드 오류는 엔진 로그에 키 이름과 허용 값이 나오므로 그대로 고칩니다.
   오래 다듬을 때는 `--window`로 이펙트 하나를 창에 띄워 두고 파일을 저장할 때마다 처음부터 같은 모양으로 다시 나오는 것을 `render_capture`·`engine_state particles`로 봅니다.
5. **후보 제시**: 방향이 다른 후보 2~3개(`_a`, `_b`, `_c`)를 한 번에 나란히 찍어 15~20초 영상과 시트를 비공개 페이지로 보여 주고, 짧은 이름으로 고르게 합니다.
6. **채택**: 고른 파일을 `content/particles/` 아래(게임 전용이면 그 게임의 `content/particles/`)로 옮기고 쓰는 프리팹에서 경로를 가리킵니다.

## 고칠 때 자주 쓰는 감

- 빛나는 불·마법은 `Additive` + `emissive_nits` 수백~수천, 끝으로 갈수록 알파를 0으로 내립니다.
- 연기는 `AlphaBlend`, 크기는 수명 동안 커지게, 알파는 처음과 끝을 0으로 둡니다.
- 불꽃·스파크는 작은 크기 + `velocity_stretch_sec` + 아래 방향 `Acceleration`입니다.
- 흐르는 연기·마법 기운은 노이즈 `texture` + `uv_scroll` + `alpha_mask` `soft_circle`, 일렁임을 더하려면 `uv_distortion`.
- 열기 아지랑이는 `Distortion` + 노이즈 `texture` + `uv_scroll` 위쪽 + `alpha_mask` `soft_circle`, `refraction_strength` 0.01~0.03.
- 타서 사라지는 효과는 `Dissolve`의 `amount`를 수명 동안 0에서 1로 올립니다.
- 너무 균일해 보이면 `random` 범위, `Rotation`, `random_start_frame`을 넓힙니다.
