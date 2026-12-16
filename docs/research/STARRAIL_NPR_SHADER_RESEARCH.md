# StarRailNPRShader의 얼굴, 앞머리, 캐릭터 그림자 분석

[stalomeow의 Unity URP 프로젝트 bf44567f](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/README.md)와 PlanaEngine `babe30c2`를 비교했다.
분석 대상은 커뮤니티 구현이며 원작의 내부 렌더링 방식은 확인하지 않았다.
공개 코드를 정적으로 추적했고 GPU 비용과 화면 품질은 측정하지 않았다.

**Plana에서 우선 검증할 문제는 얼굴 주변의 가림 물체를 구별할 수 있는가이다.**
현재 얼굴 셰이더는 장면 깊이를 읽기 때문에 같은 위치와 깊이에 들어온 손과 앞머리를 구별할 정보가 없다.
머리카락만 그린 깊이를 사용하면 이 둘을 구분할 수 있다.
다른 캐릭터의 머리카락까지 구분하려면 별도의 정보가 필요하다.

## 1. 렌더러가 준비하는 데이터

[StarRailRendererFeature.cs](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/StarRailRendererFeature.cs#L85-L149)의 생성 및 등록 순서다.
URP의 이벤트 정렬과 다른 렌더러 기능까지 포함한 실제 GPU 실행 순서는 캡처로 확인해야 한다.

| 단계 | 등록 내용 | 필요한 이유 |
|---|---|---|
| 그림자 준비 | Scene용 패스 또는 미리보기, 선택적인 Self용 패스 | 장면에 드리우는 그림자와 자기 그림자를 따로 제어 |
| 깊이 준비 | 앞머리 그림자 옵션에 따른 `HairDepthOnlyPass`, 장면 깊이 요청 | 머리카락의 깊이와 일반 가시 표면의 깊이를 별도로 제공 |
| 화면 공간 그림자 | 화면 공간 그림자와 후속 처리 패스 | 전방 셰이딩에 앞서 그림자 상태를 준비 |
| 캐릭터 그리기 | `HSRForward1` → `HSRForward2` → 일반 헤어 또는 눈 보존 경로 → `HSRForward3` → 외곽선 | 눈과 머리카락의 합성 시점을 명시 |
| 마무리 | 투명 오브젝트와 후처리 | 앞머리 전용 합성과 일반 투명 처리를 분리 |

앞머리 그림자 스위치와 앞머리 투명도 스위치는 독립적이다.
그림자가 어색할 때 투명도 경로만 바꾸면 원인을 놓칠 수 있다.

## 2. 얼굴 픽셀에서 만나는 세 가지 판정

### 얼굴 자체의 명암

[CharFaceCore.hlsl](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L98-L114)은 광원 방향에서 머리의 위쪽 성분을 제거하고, 오른쪽 벡터와의 내적으로 UV 반전 여부를 고른다.
정면과의 내적을 0~1 범위로 옮겨 얼굴 맵 알파의 임계값과 비교한다.
눈 근처에는 별도 색과 부드러운 전이 함수를 사용한다.

[Plana의 얼굴 SDF](../../engine/render/shaders/ToonShading.slang#L87-L128)도 머리 기준 투영을 쓴다.
Plana는 투영 길이가 작아지는 정수리 조명에서 원래 램프 좌표로 부드럽게 돌아가며 SDF 경계 폭을 조정할 수 있다.
두 결과를 비교할 때에는 좌우 반전 규약과 밝은 쪽의 극성을 먼저 맞춰야 한다.
정면, 좌우 측면, 정수리 순으로 광원을 이동하고 `ToonFaceSdf`에서 경계가 뒤집히는지 확인한다.

### 앞머리가 얼굴에 드리우는 그림자

[HairDepthOnlyPass.cs](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/Passes/HairDepthOnlyPass.cs#L33-L83)는 해상도 축소율과 깊이 비트를 받아 색상 없는 깊이 타깃을 준비하고 점 필터를 지정한다.
[얼굴의 깊이 비교](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L119-L172)는 투영 방식, 투영 행렬, 모델 크기와 시점 깊이로 이동 폭을 조절한다.
시점 공간 광원 방향으로 이동한 UV에서 헤어 깊이를 읽고 얼굴의 선형 깊이와 비교한다.
이 가시성과 주광의 그림자 감쇠 중 작은 값을 사용한다.

[Plana의 앞머리 처리](../../engine/render/shaders/ToonShading.slang#L143-L164)는 장면 깊이와 얼굴의 차이가 특정 구간에 있을 때만 가림을 인정한다.
이 구간은 먼 가림 물체를 배제하지만 얼굴 가까이 들어온 손도 조건을 만족할 수 있다.
깊이의 출처와 판정 함수를 동시에 바꾸면 개선 원인을 구분하기 어려우므로 첫 실험에서는 기존 거리 판정을 유지한다.

### 눈을 보존하는 앞머리 합성

[CharHairCore.hlsl](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHairCore.hlsl#L200-L232)은 장면 깊이보다 뒤에 있는 헤어 조각을 버리고 시선 각도에 따라 알파를 계산한다.
여기서 읽는 장면 깊이는 앞 절의 오프셋 헤어 깊이와 목적이 다르다.
눈 위로 여러 장의 헤어 카드가 겹치면 불투명도가 누적될 수 있어 최전면만 남기는 과정이 중요하다.

## 3. 캐릭터별 그림자의 비용이 달라지는 지점

[PerObjectShadowCasterPass.cs](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/Passes/PerObjectShadowCasterPass.cs#L33-L130)는 최대 16개 슬롯에 행렬, 영역, 캐스터 ID를 보관한다.
가시 캐스터 수의 제곱근을 올림한 값이 한 변의 타일 수다.
고정 타일 크기에서 4개가 5개로 늘면 2×2에서 3×3으로 바뀌므로 계산상 면적이 2.25배가 된다.
이는 단일 아틀라스의 면적 비율이며 프레임 시간이나 실제 할당량의 측정값은 아니다.
여러 캐릭터가 필요한 장면이라면 4↔5개와 9↔10개 경계에서 타깃 재할당과 프레임 시간 변화를 기록한다.

## 4. Plana 검증 순서

| 실험 | 고정 조건과 변경점 | 판정 지표 |
|---|---|---|
| 손이 얼굴 옆을 통과 | 카메라와 광원을 고정하고 앞머리 유무만 변경 | 앞머리가 없을 때 `ToonShadow`에서 R과 G의 차이가 생긴 얼굴 픽셀 수 |
| 두 캐릭터가 교차 | 같은 깊이 범위에서 다른 캐릭터의 머리카락만 통과 | 헤어 전용 깊이에서도 잘못 생기는 그림자 면적 |
| 카메라 줌 | 얼굴의 화면 크기를 맞춘 상태에서 거리와 FOV를 서로 보정 | 얼굴 폭 대비 그림자 이동 거리와 프레임 간 경계 떨림 |
| 얇은 앞머리 | 같은 포즈에서 전해상도와 가로·세로 절반 깊이를 비교 | 누락된 가닥, 추가 드로 수, 패스별 GPU 시간 |

`ToonShadow`의 R은 기본 그림자, G는 앞머리 감쇠까지 곱한 값이다.
기본 그림자가 이미 0인 픽셀은 두 경우의 차이가 사라지므로 직접광이 닿는 얼굴 영역에서 비교한다.
가까운 손에서 오검출이 재현될 때 헤어 전용 깊이를 우선 시험하고, 두 캐릭터 교차에서 잔여 오류가 있을 때만 소유자 구분 비용을 평가한다.

## 5. 출처와 사용 범위

[저장소](https://github.com/stalomeow/StarRailNPRShader)는 아카이브 상태이며 [LICENSE.md](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/LICENSE.md)는 GPL-3.0이다.
구현 분석의 출처는 위 커밋이다.
코드 재배포 조건과 시연 모델 및 텍스처의 권리는 별개다.
관련 비교 자료는 [JTRP의 마스크 처리](JTRP_RESEARCH.md)와 [HoyoToon의 재질 영역 처리](HOYOTOON_RESEARCH.md)다.
