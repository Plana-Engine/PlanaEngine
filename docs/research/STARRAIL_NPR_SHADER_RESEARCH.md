# StarRailNPRShader 심층 분석 — 눈을 보존하는 합성부터 캐릭터 블룸까지

**핵심 발견**　얼굴에 드리우는 그림자, 눈으로 분류할 픽셀, 눈 위에 남길 머리카락은 세 가지 별개 판정이다.
각각 광원 쪽으로 옮겨 읽은 헤어 깊이, 같은 픽셀의 장면 깊이와 얼굴 맵 G, 시선과 머리 자세에 따른 알파를 쓴다.
이 차이를 보존해야 앞머리 그림자를 약하게 만들면서 눈은 선명하게 유지하는 식의 조정이 가능하다.

분석 대상은 [stalomeow의 URP 구현 bf44567f](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/README.md)와 PlanaEngine `70601182`(C++로 만들던 때)다.
아카이브된 커뮤니티 프로젝트의 C#·ShaderLab·HLSL을 정적으로 추적했다.
원작의 내부 구현과 일치하는지는 검증하지 않았다.
수치 예시는 식의 계산 결과이며 실제 게임 장면의 측정값은 아니다.

## 1. 한 프레임의 데이터 흐름

[StarRailRendererFeature](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/StarRailRendererFeature.cs#L85-L149)의 등록부와 [ForwardDrawObjectsPass](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/Passes/ForwardDrawObjectsPass.cs#L29-L45)를 읽었다.
기본 생성자는 불투명 드로에 `AfterRenderingOpaques`, 투명 드로에 `AfterRenderingTransparents`를 지정한다.
등록 순서에 URP 이벤트 정렬, 렌더 큐와 활성화된 셰이더 패스가 더해져 최종 드로가 결정된다.

```text
가시 캐스터 선별 ── 장면용 아틀라스 ── 화면 공간 그림자
                └─ 자기 그림자용 아틀라스 ───────────┐
헤어 전용 깊이 ── 광원 쪽 깊이 비교 ──────────────────┤
장면 깊이 ────── 눈과의 거리 제한, 헤어 최전면 판정, 림   │
                                                     ↓
얼굴 색·깊이 → 눈 스텐실과 눈 음영 → 머리카락 → 몸체 → 불투명 외곽선
                                                     ↓
                          투명 재질 → 선택적 캐릭터 추출 → 블룸 → 톤 매핑
```

`enableFrontHairShadow`와 `enableTransparentFrontHair`는 서로 다른 분기를 고른다.
깊이 전용 헤어 패스는 그림자 옵션에 종속된다.
일반 장면 깊이는 앞머리 그림자가 꺼져도 눈과 림이 읽으므로 별도로 요청한다.
눈 보존 경로의 두 태그는 한 `ForwardDrawObjectsPass`의 태그 배열에 전달된다.
아래 표는 각 패스가 선택됐을 때의 상태를 기술한다.
태그 두 개만으로 같은 렌더러가 반드시 두 번 그려진다고 단정할 수 없으며 실제 드로 목록을 프레임 디버거에서 확인해야 한다.

## 2. 스텐실과 깊이가 만드는 픽셀 분류

하위 세 비트는 각각 `0x1` 캐릭터, `0x2` 눈, `0x4` 투명 영역이다.
다음 표의 읽기와 쓰기는 해당 마스크에만 적용된다.
예를 들어 참조값이 3이어도 쓰기 마스크가 1이면 눈 비트를 새로 쓰지 않는다.

| 패스와 큐 | 스텐실 동작 | 깊이·색상 동작 |
|---|---|---|
| [FaceMaskStencilClear](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceMask.shader#L61-L82) | 통과 픽셀 하위 3비트를 0으로 설정 | 양면, 깊이 기록, 화면 전체 초기화와 다름 |
| [FaceOpaque+Z](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFace.shader#L98-L126), Geometry | 비트 0만 1 | 뒷면 제거, 깊이 기록, RGB 교체 |
| [WriteEyeStencil](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFace.shader#L153-L179), Forward2 | 하위 2비트에 3 기록 | LEqual, 깊이와 색상 쓰기 끔, 프래그먼트 제거 조건 적용 |
| [EyeShadow](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharEyeShadow.shader#L56-L80), +10 | 눈 비트가 1인 곳만 유지 | 깊이 쓰기 끔, DstColor와 Zero로 기존 색에 곱함 |
| [HairOpaque 일반](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHair.shader#L113-L135), +20 | 눈 여부에 무관하게 비트 0 기록 | 깊이 기록, RGB 교체 |
| [HairPreserveEye](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHair.shader#L162-L185) | 눈 비트가 0일 때만 비트 0 기록 | 깊이 기록, RGB 교체 |
| [HairFakeTransparent](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHair.shader#L212-L245) | 눈 비트가 1일 때만 통과하고 유지 | 뒷면 제거, SrcAlpha 혼합, **깊이 기록 켬** |
| [BodyOpaque와 Outline](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBody.shader#L229-L309), +30 | 둘 다 비트 0 기록 | 몸체는 재질 Cull, 선은 앞면 제거와 깊이 기록 |
| [BodyTransparent와 Outline](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBodyTransparent.shader#L174-L255) | 본체는 비트 0과 2 기록, 선은 비트 2가 없는 곳에 비트 0 기록 | 둘 다 깊이 쓰기 끔 |

### 픽셀 하나로 검증하는 방법

기존 상위 비트가 `0x80`일 때 얼굴이 통과하면 `0x81`이다.
눈 쓰기까지 통과하면 `0x83`이 된다.
이 픽셀은 눈 보존 불투명 헤어의 NotEqual 검사에서 탈락하고 가짜 투명 헤어의 Equal 검사에서는 통과한다.
인접한 뺨 픽셀이 `0x81`이라면 반대다.
두 픽셀 모두 이후 캐릭터 전용 블룸의 비트 0 검사를 통과한다.
눈이 잘못 보일 때는 최종 이미지에 앞서 이 경계의 스텐실 값과 장면 깊이를 나란히 확인하는 것이 빠르다.

## 3. 얼굴 셰이딩을 입력별로 분해하기

[얼굴 명암](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L96-L116), [표정과 주광 합성](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L150-L216), [눈 쓰기](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L220-L241)에서 채널마다 소비자가 다르다.

| 입력 | 용도 | 틀렸을 때 예상 증상 |
|---|---|---|
| FaceMap R | 얼굴색과 눈 음영 사이의 보간, 일정 구간의 눈 밝기 보존, 눈 주위 표정색 | 눈이 주변 피부와 같은 명암으로 움직임 |
| FaceMap G | 눈 스텐실을 쓸 후보를 선택 | 눈 위 머리카락의 투명 범위가 옆으로 샘 |
| FaceMap B | 시선과 머리 정면의 내적에 따른 코선 임계값 | 옆얼굴에서 코선이 남거나 정면에서 소실 |
| FaceMap A | 광원 방향으로 읽을 좌우 반전 SDF 경계 | 광원 반대편이 밝아지거나 좌우 전환이 틀림 |
| 표정 맵 R/G/B | 볼 색, 수줍음 표현, 얼굴의 추가 어둠을 순차 적용 | 표정이 많아질수록 겹치는 부분의 색이 달라짐 |
| 기본색 A | 알파 클립에 사용 | 눈과 얼굴의 가시 범위가 끊김 |

얼굴 맵의 원래 UV와 좌우 반전한 알파 조회를 구분해야 한다.
모델 유형과 `_FACEMAPUV2_ON`에 따라 두 번째 UV를 사용하는 분기가 있다.
G가 정상이더라도 서로 다른 UV를 사용하면 밝은 눈의 영역과 머리카락을 비추는 영역이 어긋날 수 있다.

### 3.1 SDF와 눈 밝기

머리의 위쪽 단위 벡터를 `U`, 정면과 오른쪽을 `F, R`, 광원 방향을 `L`이라고 하자.
`P=normalize(L−U·dot(U,L))`로 수평 방향을 만들고 `dot(P,R)>0`이면 U 텍스처 좌표를 반전한다.
`h=(dot(F,P)+1)/2`가 `1−A` 이상이면 밝은 면이다.
그 결과에 주광 가시성을 곱해 그림자색과 흰색을 보간한다.

| 수평 광원 | h | 밝게 판정되는 A의 조건 |
|---|---:|---|
| 정면 | 1 | 0 이상 |
| 측면 | 0.5 | 0.5 이상 |
| 후면 | 0 | 정확히 1인 경우 |

눈은 같은 h에 0.3~0.5의 부드러운 전이를 적용한다.
R이 `[0.1, 0.8)`에 속하면 `_EyeAlwaysLit`으로 조명에 의한 변화량을 줄일 수 있다.
G가 높아서 스텐실이 쓰인 모든 곳이 이 구간에 해당하는 것은 아니다.
정수리 광원에서는 수평 투영 길이가 0에 가까워진다.
[Plana의 SDF](../../engine/render/shaders/ToonFace.slang)는 이 길이로 원래 램프와 섞으므로 그 동작은 유지할 가치가 있다.

### 3.2 앞머리 그림자와 눈 보존은 독립적이다

[HairDepthOnlyPass](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/Passes/HairDepthOnlyPass.cs#L33-L101)는 `HSRHairDepthOnly` 태그를 불투명 큐에서 선택한다.
[헤어의 깊이 패스](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHair.shader#L367-L392)는 일반 DepthOnly와 별개다.
깊이 전용 타깃의 너비와 높이를 설정된 배율로 나누고 점 필터와 Clamp를 쓴다.

[GetHairShadow](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L119-L172)에서 기본 이동 폭은 거리 파라미터에 비례한다.
원근이면 투영 행렬의 세로 배율을 2.414로, 직교이면 1.5996으로 나눈 계수를 적용한다.
모델 크기에 비례하고 선형 깊이에 반비례하는 보정과 X축의 화면 높이 로그 보정도 있다.
뷰 공간 광원의 XY 성분으로 이동한 위치에서 헤어 깊이를 읽는다.
가림 표면이 더 가까우면 얼굴의 주광 가시성을 낮춘다.
[JTRP](JTRP_RESEARCH.md)는 복원한 위치의 카메라 거리와 바이어스를 비교한다는 점에서 다르다.

반면 눈 스텐실은 **현재 픽셀**의 `|장면 깊이−눈 깊이| ≤ 최대 거리×모델 배율`과 `G≥0.5`를 요구한다.
둘 중 하나라도 실패하면 스텐실을 기록하지 않는다.
가까운 다른 물체나 얼굴 뒤의 큰 눈 메시가 투명 영역을 만드는 현상을 줄이는 조건이다.

### 3.3 눈 위에 남길 머리카락

[HairFakeTransparentFragment](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHairCore.hlsl#L201-L235)는 장면 깊이보다 뒤인 헤어 조각을 먼저 버린다.
남은 헤어에는 일반 헤어와 같은 조명을 계산하고 시선을 머리의 수평면과 수직면에 각각 투영한다.
각 투영이 정면에서 벗어나는 각도를 θ와 φ라고 하면 다음과 같다.

```text
수평 불투명도 = clamp((1−max(0, cos θ))/0.658, 0, 1)
수직 불투명도 = clamp((1−max(0, cos φ))/0.293, 0, 1)
최종 알파 = max(수평 불투명도, 수직 불투명도, 재질 최솟값)
```

재질 최솟값이 0.25라면 정면에서 0.25, 수평 45°에서 약 0.445, 수직 45°에서는 약 1이다.
수평 약 70°에서도 거의 불투명해진다.
정면에서는 눈이 보이고 옆에서는 머리카락 뒤로 감춰지는 이유다.
동일한 알파 0.25를 두 겹 연속 혼합하면 유효 알파는 `1−0.75²=0.4375`다.
최전면 깊이 판정이 무너지면 같은 재질 설정으로도 눈이 더 어두워질 수 있다.

## 4. 의상과 머리카락의 셰이딩

### 4.1 하나의 라이트맵, 두 종류의 좌표

[재질 인덱스](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBodyMaterials.hlsl#L25-L42)는 `clamp(floor(8A),0,7)`이다.
[몸체](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBodyCore.hlsl#L155-L254)는 이 인덱스로 반사, 림, 블룸 등의 파라미터 묶음을 선택한다.
[램프 함수](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharRenderingHelpers.hlsl#L145-L190)는 같은 알파에 0.05를 더한 값을 세로 좌표로 쓴다.
재질 번호에서 행 중앙을 다시 계산하는 방식과 결과가 다르다.
예를 들어 A가 0.25와 0.36이면 두 경우 모두 ID 2이지만 램프 V는 0.30과 0.41이다.
따라서 ID가 안정적이어도 텍스처 가장자리의 필터링과 주소 모드에 따라 색이 달라질 수 있다.

| 입력 | 몸체 경로 | 헤어 경로 |
|---|---|---|
| LightMap R | 반사 강도와 화면 림 폭 | 같은 공유 함수가 사용 |
| G | AO, 게임 모델에서는 정점 R도 곱함 | 동일한 AO 계산 |
| B | 반사 임계값을 낮추는 방향 | 같은 임계값에 시선 기반 반사 입력 |
| A | 재질 ID와 램프 V | 단일 재질 플래그로 램프 V가 0.05 |
| 기본색 A | 클립과 발광 마스크, 몸체 출력 알파 | 클립·발광과 별도로 눈 위 알파 계산 |

`h=(N·L+1)/2`, `a=AO`라 하면 가로 좌표의 첫 단계는 `min(1,4ha)`다.
계수 4는 길이 2의 동일 성분 벡터 두 개를 내적하고 AO에 2를 곱한 결과다.
이를 최소 0.001로 제한하고 0.75를 곱해 0.25를 더한다.
광원 가시성에 따라 0.20과 이 값을 섞은 뒤 AO가 0.05 미만이면 0, 0.95 초과이면 1로 덮어쓴다.
마지막 두 조건은 주광의 그림자보다 우선한다.

| h | a | 완전한 직접광에서의 램프 U | 해석 |
|---:|---:|---:|---|
| 0.50 | 0.04 | 0 | 고정 어둠 |
| 0.50 | 0.25 | 0.625 | 중간색 |
| 0.50 | 0.50 | 1 | 포화 |
| 0 | 0.96 | 1 | 뒤를 향해도 고정 밝음 |

같은 좌표에서 차가운 램프와 따뜻한 램프를 각각 읽어 색을 보간한 뒤 기본색, 광원색, 거리 감쇠를 곱한다.
광원색만 바꾸는 것과 달리 램프 내부의 경계색도 따로 이동시킬 수 있다.

### 4.2 하이라이트가 시선과 조명을 따라가는 방식

[반사 함수](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharRenderingHelpers.hlsl#L207-L223)의 입력은 `x=max(0.01,q)^n × 그림자 가시성 × 제한한 거리 감쇠`다.
임계값은 `t=1.03−B`이고 강도는 `smoothstep(t−r,t+r,x) × R × 재질 강도`다.
여기서 `n`은 집중도, `r`은 명암 경계 폭이다.
거칠기를 물리 기반 GGX 분포의 거칠기와 같은 단위로 해석하면 안 된다.

- 몸체는 `q=N·H`를 쓴다.
  광원 방향이 바뀌면 반사 위치도 바뀐다.
- [머리카락](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHairCore.hlsl#L110-L183)은 빛을 받는 쪽에서 `q=N·V`를 쓰고 반대쪽이면 0을 넣는다.
  카메라와 머리 자세를 고정하고 광원만 움직일 때 위치는 시선에 묶이고 감쇠와 조명 방향 조건은 변한다.
- [Plana](../../engine/render/shaders/ToonHair.slang)는 접선과 반각 벡터를 이용한다.
  머리카락의 빛 띠가 어느 쪽을 따라가야 하는지는 두 구현을 동일한 궤도에서 촬영해 선택할 수 있다.

[스타킹 처리](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBodyCore.hlsl#L113-L136)는 기본색 단계에서 두 번 샘플한다.
R은 적용 영역과 어두운 가장자리 강도, G는 밝은 성분, 별도 스케일로 읽은 B는 표면의 미세 변화에 쓰인다.
시선과 법선의 내적으로 어두운 가장자리와 밝은 중심을 따로 만들기 때문에 직접광을 끈 상태에서도 시점에 따른 기본색 변화를 볼 수 있다.

### 4.3 림, 추가광, 최종색

[림 마스크](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharRenderingHelpers.hlsl#L248-L324)는 `cross(V,N).y`의 부호로 좌우를 정해 수평으로 장면 깊이를 읽는다.
픽셀 폭은 화면 높이, 투영 배율, R, 모델 배율과 깊이 비의 제곱근에 의존한다.
깊이 차를 모델 배율로 나눈 값이 0.12~0.18 사이에서 켜지고 프레넬과 디더 감쇠가 곱해진다.
어두운 림은 시점 공간의 방향을 옮겨 별도로 계산한다.

[몸체의 최종 합성](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBodyCore.hlsl#L242-L290)은 확산광, 반사, 밝은 림, 발광을 더한 다음 어두운 림을 곱한다.
따라서 발광도 이 단계의 영향을 받는다.
[추가광 결합](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharRenderingHelpers.hlsl#L350-L359)은 두 RGB 합에서 색상·채도를 얻고 HSV의 V만 두 입력의 큰 값으로 교체한다.
함수 이름에 Luminance가 있지만 물리적 휘도 보존과는 차이가 있다.
예를 들어 순수 빨강과 초록은 합쳐서 노랑이 되며 V는 1이지만 지각 휘도는 어느 입력과도 같지 않다.
추가광 순서에 따라 중간값이 달라질 수 있어 서로 다른 세 색을 순열로 비교할 가치가 있다.

## 5. 캐릭터 그림자의 자료구조와 비용

[ShadowCasterManager](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/PerObjectShadow/ShadowCasterManager.cs#L49-L148)는 장면과 자기 그림자 용도에 따라 후보를 컬링하고 제한된 우선순위 버퍼에 모은다.
[PerObjectShadowCasterPass](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/Passes/PerObjectShadowCasterPass.cs#L33-L130)는 최대 16개의 행렬·사각형·캐스터 ID를 준비하고 가시 수 `n`에 대해 한 변 `ceil(√n)`개 타일을 사용한다.

| 가시 수 | 한 변의 타일 | 512픽셀 타일, 깊이 16비트로 가정한 단일 아틀라스 |
|---|---:|---:|
| 1 | 1 | 0.5 MiB |
| 2~4 | 2 | 2 MiB |
| 5~9 | 3 | 4.5 MiB |
| 10~16 | 4 | 8 MiB |

예시의 512와 16비트는 비교 조건이다.
두 용도를 함께 사용할 때는 각 가시 수로 계산한 용량을 더해야 한다.
4→5개에서 면적이 2.25배가 되는 것과 GPU 시간이 같은 비율로 늘어나는 것은 별개다.

- [Scene 경로](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Shadow/PerObjectShadow.hlsl#L32-L99)는 각 행렬로 위치를 변환하고 영역 밖이면 가시성 1을 반환한다.
  영역 안의 가시성은 최솟값으로 결합하며 [화면 패스](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Shadow/ScreenSpaceShadows.shader#L60-L78)가 일반 실시간 그림자와 다시 최솟값을 취한다.
- [Self 경로](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Shadow/PerObjectShadow.hlsl#L133-L149)는 ID 차이가 0.001 이내인 항목을 찾아 해당 타일에서만 평가한다.
  못 찾으면 1을 반환한다.
  두 경로 모두 최악의 경우 n개의 후보를 검사하지만 자기 그림자는 일치 후 곧바로 반환한다.
  행렬 변환 횟수와 실제 PCF 텍스처 조회 횟수를 구분해야 한다.

### 캐릭터에 실제로 들어가는 그림자

[캐릭터용 주광 함수](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharRenderingHelpers.hlsl#L362-L388)는 그림자 계산이 켜져 있을 때 주광 그림자 맵을 직접 샘플하며 소프트 필터 품질을 Low로 지정하고 거리에 따른 페이드를 적용한다.
광원 레이어가 맞지 않으면 거리 감쇠와 그림자 가시성 모두 0으로 둔다.
화면 공간 그림자 패스가 등록돼 있다는 사실만으로 모든 캐릭터 부위가 그 화면 결과를 그대로 읽는다고 볼 수 없다.

| 표면 | 주광 이외에 결합하는 가시성 | 분리 검증 |
|---|---|---|
| [몸체](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharBodyCore.hlsl#L190-L198) | 선택적 캐스터 ID 기반 자기 그림자와 최솟값 | 팔이 몸통에 드리우는 그림자만 토글 |
| [얼굴](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharFaceCore.hlsl#L166-L174) | 앞머리 깊이 가시성과 최솟값 | 앞머리 옵션만 토글하고 뺨의 마스크 비교 |
| [헤어](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/CharHairCore.hlsl#L107-L122) | 주광 취득 뒤 단일 재질 명암 경로 | 앞머리 전용 깊이와 헤어 표면의 조명 결과를 별도 캡처 |

## 6. 외곽선, 모션 벡터와 후처리

[외곽선 정점 처리](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharOutline.hlsl#L62-L122)는 게임 모델의 정점 알파 또는 다른 모델의 고정 배율을 사용한다.
뷰 공간 법선 Z를 −0.1로 바꿔 화면 평면 쪽으로 확장하고 모델 배율을 반영한 깊이 이동을 더한다.
거리 보정 인자를 0.04~0.1로 제한하므로 극단적인 근접·원거리까지 일정한 픽셀 폭을 보장하지 않는다.

[속도 패스](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharMotionVectors.hlsl#L49-L129)는 현재 비지터 행렬과 이전 프레임 행렬을 사용한다.
이전 정점이 제공되면 변형 전후 위치를 따로 쓰며, 일반 경로는 현재와 이전 NDC의 차이를 절반으로 바꿔 UV 속도를 만든다.
이 함수에는 외곽선의 정점 확장이 없다.
카메라가 정지한 채 표정만 바뀌는 장면에서 선과 기본 표면의 속도가 다른지 확인할 이유다.

[캐릭터 블룸 추출](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Postprocessing/Bloom.shader#L249-L269)은 스텐실 비트 0을 검사한다.
[실행부](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Runtime/Passes/PostProcessPass.cs#L285-L394)는 캐릭터만 선택했을 때 원본 깊이 타깃과 별도 색상 타깃을 묶는다.
선별 후 축소 체인과 아틀라스의 수평·수직 필터를 실행하고 가장 큰 블러 결과를 Uber 패스에 전달한다.
[필터](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Postprocessing/Bloom.shader#L96-L157)는 색을 상한으로 제한한 후 채널마다 임계값을 뺀다.
[최종 처리](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Postprocessing/UberPost.shader#L85-L129)는 블룸을 더한 다음 선택적으로 ACES 곡선을 적용한다.
입력 선별만으로 블러가 캐릭터 실루엣 밖에 퍼지는 것까지 차단하지는 않는다.

## 7. Plana에 옮길 때의 실험 설계

[Plana의 기존 스텐실](https://github.com/Plana-Engine/PlanaEngine/blob/a7c0aa7e6f3b605f3426523ba5cf836f47538f62/engine/render/src/RendererPipelinesSurfaces.cpp)은 헤어를 표시한 뒤 일치하는 픽셀에서 깊이 검사를 끄는 경로가 있다.
위 표의 눈 비트와 의미가 다르므로 같은 참조값을 재사용하기 전에 쓰는 패스와 읽는 패스를 짝지어야 한다.
[현재 그림자](../../engine/render/shaders/ToonFace.slang)는 장면 깊이를 읽는다.
우선 가림의 출처만 바꾸고 거리 판정과 램프는 고정한다.

```text
광원 쪽의 헤어 깊이 → 얼굴 조명 가시성
같은 픽셀의 장면 깊이와 눈 깊이 + 눈 마스크 → 합성 허용 영역
같은 픽셀의 최전면 헤어 + 머리 기준 시선 → 눈 위 알파
캐릭터 색상과 캐릭터 비트 → 블룸 입력
```

| 대조 실험 | 통제할 요소 | 판정 |
|---|---|---|
| 앞머리 없는 얼굴에 손만 통과 | 카메라·광원·거리 판정 고정 | 직접광을 받는 얼굴의 `ToonShadow` R−G가 손 때문에 변하는 면적 |
| 캐릭터 두 명이 교차 | 상대의 머리카락만 얼굴 옆을 지나게 함 | 전용 깊이에서도 잘못 생기는 그림자와 눈 비트 누출 |
| 헤어 카드 한 겹과 두 겹 | 정면, 수평 45°, 수직 45°를 반복 | 동일 픽셀의 알파 누적과 깊이 쓰기 전후 결과 |
| 전해상도와 절반 깊이 | TAA를 끈 뒤 동일 시퀀스에서 다시 켬 | 가닥 누락률, 그림자 경계의 프레임 간 변위, 추가 GPU 시간 |
| 캐스터 4↔5, 9↔10 | 동일 타일 크기와 깊이 형식 | 재할당 횟수, 아틀라스 사용량, 프레임 시간 상위 지연 |

1920×1080의 16비트 헤어 깊이는 단일 샘플 기준 약 3.96 MiB이고 두 축을 절반으로 줄이면 약 0.99 MiB다.
타깃을 축소해도 헤어 정점 처리와 드로 수가 같은 비율로 줄어들지는 않는다.
처음에는 손의 오검출과 가닥 손실을 비교하고, 다른 캐릭터의 머리카락까지 문제가 될 때 소유자 ID 비용을 평가한다.

## 8. 자료 범위

[저장소와 프리뷰](https://github.com/stalomeow/StarRailNPRShader), [설정 문서](https://srshader.stalomeow.com/), [GPL-3.0 원문](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/LICENSE.md)을 구분해 참조할 수 있다.
분석은 위 고정 커밋에 근거한다.
시연 모델·텍스처는 보고서에 포함하지 않았다.
