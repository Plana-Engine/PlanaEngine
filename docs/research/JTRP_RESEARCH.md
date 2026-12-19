# JTRP 심층 분석 — 머리카락 깊이, 명암 설계와 외곽선 합성

**결론**　JTRP에서 Plana에 가장 직접적인 단서는 머리카락의 깊이를 별도 색상 타깃에 기록해 얼굴의 첫 번째 명암 경계에 주입하는 방식이다.
머리카락 하이라이트는 시점에 따른 띠의 위치와 작가가 그린 폭·마스크를 분리한다.
두 장치는 같은 헤어 모델을 쓰지만 전자는 화면 공간의 가림, 후자는 머리 기준의 재질 표현을 해결한다.

분석 대상은 Jason Ma의 [JTRP 06155794](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/README.md)와 PlanaEngine `70601182`다.
고정 커밋의 ShaderLab 선언, C# 등록부, HLSL 입출력을 대조했다.
아래 수치 예시는 수식에서 계산했고 Unity 프레임 캡처나 GPU 실측은 하지 않았다.

## 1. 어떤 셰이더가 실제로 연결되는가

저장소 안에 이름이 비슷한 두 구현이 있다.
[HDRPToon.shader의 ForwardOnly와 JTRPFace](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/HDRPToon.shader#L1059-L1222)는 둘 다 `ShaderPassForwardUTS.hlsl`을 포함한다.
얼굴 쪽은 `JTRP_FACE_SHADER`를 정의한다.
이 문서의 2~5절은 이 진입점에서 확인한 동작이다.

별도의 [LitToonForwardPass.hlsl](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/LitToonForwardPass.hlsl#L38-L91)은 `ToonLighting.hlsl` 계열의 함수로 다른 최종색을 만든다.
여기에는 별도 정점색 출력과 GGX 선택지가 있지만 이를 위의 HDRPToon 경로가 실행한다고 가정하면 틀린 분석이 된다.
6절에서 두 계산을 비교한다.

| 렌더 작업 | 상태와 출력 | 확인 범위 |
|---|---|---|
| 일반 표면 | `ForwardOnly`, LEqual, 재질별 ZWrite·Cull·스텐실, SrcAlpha 혼합 | [패스 선언](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/HDRPToon.shader#L1059-L1080) |
| 가림 데이터 | `JTRPMask`, Cull Off, BlendOp Max, 단일 깊이값을 색상에 출력 | [패스 선언](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/HDRPToon.shader#L1257-L1273) |
| 얼굴 | `JTRPFace`, LEqual, 재질별 깊이 쓰기·스텐실, SrcAlpha 혼합 | [얼굴 선언](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/HDRPToon.shader#L1148-L1192) |
| 확장 외곽선 | `SRPDefaultUnlit`, Cull Front, 일반 알파 혼합 | [Outline](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/HDRPToon.shader#L1229-L1254) |
| 화면 외곽선 | 풀스크린, ZTest Always, ZWrite Off | [후처리 선언](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/PostProcess/PostProcessOutline/PPOutline.shader#L213-L232) |

이 표는 의존성 목록이다.
실제 프레임에서 어떤 재질이 어느 패스에 참여하는지는 패스 활성화와 HDRP 삽입 지점에 달려 있다.
[CustomPassJTRP.Execute](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/RenderPipeline/CustomPassJTRP.cs#L98-L165) 내부에서 확정할 수 있는 순서는 마스크 초기화 및 그리기 → 얼굴 타깃 복구와 마스크 바인딩 → 얼굴 그리기 → 선택한 추가 외곽선 처리다.

## 2. 얼굴에 떨어지는 앞머리 그림자

### 2.1 쓰기부터 읽기까지

1. [타깃 생성](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/RenderPipeline/CustomPassJTRP.cs#L45-L55)에서 카메라 크기의 `R32_SFloat` 한 장을 만든다.
   실행부는 0으로 지우고 `JTRPMask` 태그의 렌더러 목록을 그린다.
   Hair 레이어 필터는 주석이므로 이름에 Hair가 있는 오브젝트만 그린다고 볼 수 없다.
2. [마스크 셰이더](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/ShaderPassJTRPMask.hlsl#L19-L38)는 정점의 뷰 공간 Z에 `_HairZOffset`을 더하고 재투영한다.
   정점색도 보간하지만 프래그먼트에서 반환하는 값은 `i.position.z`다.
   C# 주석에 적힌 정점색과 실제 타깃의 값이 다르다.
3. [얼굴의 소비 함수](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/JTRPFunction.hlsl#L27-L45)는 광원을 뷰 공간 XY로 투영해 정규화한다.
   얼굴과 카메라의 거리를 폭 램프의 입력으로 쓰고, 결과에 재질 폭을 곱해 픽셀 이동량을 얻는다.
4. 이동한 픽셀의 저장 깊이와 **그 픽셀의 UV**로 월드 위치를 복원한다.
   복원한 위치와 얼굴 위치 각각에서 카메라까지의 유클리드 거리를 구해 바이어스와 함께 비교한다.

| 기호 | 의미 | 단위 |
|---|---|---|
| `p, q` | 현재 얼굴 픽셀과 광원 쪽으로 이동한 픽셀 | 렌더 타깃 픽셀 |
| `dF, dH` | 카메라에서 얼굴, 복원된 가림 표면까지 거리 | 같은 월드 길이 단위 |
| `b` | 읽기 단계에서 가림 거리에 더하는 허용 폭 | 월드 길이 |
| `V` | 이 판정 뒤 남은 가시성 | 0~1 |

판정은 `dH + b < dF`일 때 가시성을 0으로 낮추고 그 외에는 기존 값을 유지한다.
예를 들어 `dF=2.00, dH=1.97, b=0.01`이면 그림자가 생긴다.
`b=0.03`으로 경계가 같아지면 수학적으로 가려지지 않는다.
정점의 Z 이동은 투영 위치와 기록값을 모두 바꿀 수 있고 읽기 바이어스는 비교만 바꾼다.
두 파라미터를 하나처럼 튜닝하면 시점 변화에 따라 원인을 추적하기 어렵다.

### 2.2 결과를 좌우하는 깊이 규약

- 선언된 Max 연산이 실제로 활성화되고 가까운 면일수록 큰 깊이를 쓰는 경우, 0으로 지운 타깃에서 여러 가닥 중 가까운 면을 남길 수 있다.
  `BlendOp Max` 선언만으로 실제 혼합 활성화 여부까지 확정할 수 없으므로 캡처에서 블렌드 상태와 겹치는 두 픽셀의 결과를 확인해야 한다.
- 정방향 깊이에서 같은 초기값과 최대 연산을 쓰면 의미가 달라진다.
  Plana에서는 [선형 깊이 취득부](../../engine/render/shaders/ToonShading.slang#L28-L60)를 기준으로 빈 픽셀과 비교 방향을 먼저 정해야 한다.
- 카메라와 광원 방향이 나란하면 투영 XY 길이가 0에 접근한다.
  광원을 시선 축을 통과하도록 움직여 그림자가 갑자기 반대쪽으로 튀는지 확인한다.
- 복원된 방사 거리와 뷰 Z는 같지 않다.
  광축과 60°를 이루는 광선에서 뷰 깊이 2인 점의 방사 거리는 4다.
  같은 뷰 깊이의 이웃도 화면 가장자리에서는 서로 다른 방사 거리를 갖는다.

## 3. 두 단계 명암과 다중 광원

[주광 선택과 추가 방향광](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/ShaderPassForwardUTS.hlsl#L249-L278)에서 주광 인덱스를 고르고 `_SHADINGGRADEMAP`에 따라 두 함수 중 하나를 호출한다.
나머지 방향광은 별도 기여로 더한다.

### Double Shade의 색 경계

[첫 번째와 두 번째 색 선택](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/DoubleShadeWithFeatherMainLight.hlsl#L109-L128)을 읽기 쉽게 정리한다.
[법선 혼합](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/DoubleShadeWithFeatherMainLight.hlsl#L101-L106) 뒤 얻은 `h`를 Half Lambert, `s`를 시스템 그림자 반영 후의 밝기, `v`를 헤어 가시성, `t`를 경계, `f>0`을 페더 폭, `m`을 위치 맵의 R이라고 두자.
해당 식의 마스크는 `M(x)=clamp(1 − m·(x − t + f)/f, 0, 1)`이다.
페더가 0으로 바뀌는 오버라이드 모드는 분모가 0이 될 수 있으므로 아래 해석에서 제외했다.
첫 경계에는 `x=s·v`, 두 번째에는 `x=h`가 들어가며 각각의 경계와 위치 맵은 독립적이다.

- `m=1`이면 `x=t−f`에서 완전한 그림자, `x=t`에서 밝은 면이 된다.
- `m=0`이면 입력과 무관하게 해당 마스크가 1이다.
- 색 선택은 `mix(기본색, mix(1차색, 2차색, M₂), M₁)`이다.
  따라서 앞머리가 첫 경계를 완전히 가리더라도 두 번째 명암은 광원 방향에 따라 달라진다.
  최종 RGB 전체를 검게 곱하는 처리와 시각적 차이가 생기는 지점이다.

[Shading Grade 경로](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/ShadingGrademapMainLight.hlsl#L107-L128)는 헤어 판정을 등급 값에 직접 결합한다.
같은 폭과 바이어스를 쓰더라도 중간값이 다르므로 두 경로의 튜닝을 비교할 때는 최종색과 함께 첫 마스크를 기록해야 한다.

### 국소광과 밝기 상한

[국소광 순회와 출력](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/ShaderPassForwardUTS.hlsl#L423-L535)은 타일의 광원 목록을 읽고 렌더링 레이어를 검사한 뒤 각 광원의 방향과 색을 보조광 함수에 전달한다.
이 호출부에서 거리 제곱의 역제곱근은 방향 정규화에 쓰인다.
이 줄만으로 물리적 거리 감쇠가 적용됐다고 판정할 수 없다.

직접광 합계에는 채널별 포화 처리가 들어가고 그 뒤 환경 기여와 발광이 더해진다.
이 분기의 환경색은 세 채널 모두 0.2로 지정돼 있다.
예컨대 직접광 합계가 `(1.4, 0.8, 0.3)`이면 환경광과 발광 전 값은 `(1, 0.8, 0.3)`이다.
[Plana의 국소광](../../engine/render/shaders/LocalLighting.slang#L158-L189)은 각 광원의 최대 채널을 기준으로 RGB에 동일한 축척을 곱한다.
여러 색 조명이 겹칠 때 채도와 블룸 입력이 달라지므로 노출을 고정해 비교할 필요가 있다.

## 4. 머리카락 하이라이트와 림라이트

[주광 합성부](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/DoubleShadeWithFeatherMainLight.hlsl#L128-L263)는 명암색 위에 하이라이트, 림, MatCap을 결합하고 접선 하이라이트와 화면 공간 림을 추가한다.
MatCap은 곱셈과 덧셈 사이를 섞으며 그림자 안에서의 기여도 별도로 제어한다.
마지막 두 함수에 전달되는 값은 각각 `1−그림자`와 `그림자`다.
이 극성을 혼동하면 역광에서 두 효과가 거꾸로 바뀐다.

### 헤어 띠의 생성

[GetTangentHighLight](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/JTRPFunction.hlsl#L99-L158)는 머리 중심에서 표면까지의 벡터에 축별 배율을 적용한 뒤 정규화해 타원체의 기준 방향을 만든다.
머리 위쪽 벡터를 이용한 이중 외적으로 구면 접선을 구하고, 시선과의 내적 및 구면 위치의 높이를 조합한다.
이 때문에 가닥별 노멀 차이가 커도 머리 전체를 가로지르는 띠를 디자인할 수 있다.

| 제어 입력 | 실제 소비 | 분리 실험 |
|---|---|---|
| 마스크 R | 기울기 램프와 함께 두 띠의 기준 위치를 이동 | R만 선형 증가시킨 평면에서 띠의 기울기 확인 |
| G | 마스크 램프와 곱해 두 띠의 감쇠 제어 | 한 가닥만 G를 0으로 두고 마스크 강도를 최대로 설정 |
| B | 오프셋 램프와 함께 좁은 띠의 중심 이동 | 넓은 띠가 고정되는지 확인 |
| A | 폭 램프와 함께 좁은 띠의 폭 제어 | 폭이 0에 접근할 때 비정상 값 검사 |
| 색·마스크·오프셋·폭 램프 | 머리 또는 카메라의 오른쪽 방향에 대한 각도와 각각의 반복·위상 사용 | 카메라만 회전해 띠가 머리에 붙는지 화면을 따라가는지 확인 |
| 기울기 램프 | 구면 방향과 머리 위쪽의 내적 사용 | 고개를 숙여 수직 분포 확인 |

좁은 띠와 넓은 띠는 중심과 폭이 다르고 채널별 최댓값으로 합쳐져 원래 색에 더해진다.
소스상 활성 경로에는 램프 조회 다섯 곳과 마스크 조회 한 곳이 있다.
[Plana의 헤어](../../engine/render/shaders/ToonShading.slang#L196-L226)는 접선 기반 반사 로브를 사용한다.
첫 실험에서는 기존 로브를 유지하고 머리 중심 기준으로 폭과 위치를 조절하는 항만 추가해 어떤 차이가 생기는지 볼 수 있다.

### 림과 가림의 차이

[GetSSRimLight](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/JTRPFunction.hlsl#L177-L198)는 뷰 공간 법선과 광원 방향의 정렬도, 폭 램프, 마스크 R로 오프셋을 정한다.
이웃이 더 멀수록 림을 드러내며 마스크 A와 그림자 계수로 강도를 정한다.
앞머리 그림자는 가까운 이웃을 찾고 림은 먼 이웃을 찾는다.
같은 깊이 텍스처를 재활용하더라도 후보 표면과 비교 부호가 다르다.

## 5. 외곽선 세 경로의 비용과 실패 조건

| 경로 | 선이 생기는 조건 | 대표적인 실패 조건 |
|---|---|---|
| [후면 확장](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/UnityChanToonShaderVer2_Project-hdrp-2.2.0-preview1/Runtime/Shaders/HDRPToonOutline.hlsl#L78-L154) | 법선·베이크 법선 또는 위치 방향으로 확장한 후면이 노출됨 | 분리된 법선에서 틈이 나거나 작은 장식이 선에 묻힘 |
| [화면 외곽선](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/PostProcess/PostProcessOutline/PPOutline.shader#L155-L215) | 깊이 변화, 법선의 꺾임, 시선에 따른 곡면 변화 | 해상도와 거리, 배경의 미세한 기복에도 반응 |
| [절차 지오메트리](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/RenderPipeline/GeometryOutline/GeometryOutline.cs#L45-L190) | 베이크한 메시와 보조 버퍼를 이용해 점 목록으로 절차 드로 | 스킨 갱신 및 버퍼 업로드 비용을 GPU 셰이더 시간만으로 놓칠 수 있음 |

후면 확장 경로는 거리별 폭 램프, 가시 거리 감쇠, 외곽선 텍스처 R을 결합한다.
전역 비활성화 분기와 Z 오버드로 모드도 폭에 영향을 준다.
색에는 광원 강도 정규화, 베이스색 제곱과의 혼합, 별도 선 텍스처가 관여한다.

화면 외곽선의 [깊이와 법선 필터](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/PostProcess/PostProcessOutline/JiffycrewPPLineCommon.cginc#L88-L181)는 서로 다른 신호를 검출한다.
실루엣은 깊이의 가로·세로 차분 크기다.
꺾임은 마주 보는 네 법선 쌍의 내적에 가로·세로 2, 두 대각선 1의 가중치를 적용한다.
`C=2·(1−가중평균 내적)`이므로 평면이면 0이고 가로 쌍만 직각이고 나머지가 평행하면 2/3이다.
중심 법선을 읽는 선언은 있으나 이 식의 결과에는 쓰이지 않는다.
곡면선은 시선의 접평면 투영 방향을 따라 양옆의 시선·법선 관계를 비교한다.
세 종류의 색을 배경색에 곱하기 때문에 두 선이 겹친 곳은 각각을 따로 본 것보다 어두워질 수 있다.

## 6. 별도 LitToon 구현에서 배울 것

[입력과 합성](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/LitToonForwardPass.hlsl#L49-L91)에서 `_MainTex` RGB는 색, A는 선택적 투명도로 쓰인다.
`_ShadowMap.a`는 고정 그림자, `_ShadowColorMap.rgb`는 음영색, `_NormalMap`은 접선 노멀을 제공한다.
`_LightMap`을 샘플하는 코드가 있어도 최종 출력에서 각 채널이 실제로 소비되는지 별도로 봐야 한다.
두 번째 출력은 정점색이다.
이 출력과 2절의 `JTRPMask`는 별개의 데이터다.

- [법선과 명암](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ToonLighting.hlsl#L36-L108)은 원래 법선과 노멀맵 법선을 혼합해 확산 경계를 정한다.
  [경계 함수](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ForwardFunction.hlsl#L6-L26)는 `clamp((t−h·v)/f,0,1)`이다.
  `t=0.6, f=0.2, h=0.5`일 때 가시성 1이면 0.5, 0.5이면 1이다.
  고정 그림자는 첫 강도의 하한으로 쓰이며 고정색 곱에도 관여한다.
- [반사](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ToonLighting.hlsl#L112-L159)는 GGX형 또는 경계형과 거듭제곱형의 조합이다.
  GGX 분기에서 `α=roughness²`이고 분포의 분자는 `α²`이다.
  첫 강도는 프레넬의 기준값과 출력 배율에 모두 쓰이므로 한 번의 강도 변경이 단순한 선형 밝기 변경을 뜻하지 않는다.
- [국소광](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ToonLighting.hlsl#L162-L264)은 광원별 그림자와 단계형 확산, 반사를 누적한다.
  [MatCap](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ForwardFunction.hlsl#L82-L129)은 뷰 법선과 카메라 롤을 보정하고 지정한 밉을 샘플한다.
  최종 반사에는 국소광 반사, 주광 반사, MatCap 중 채널별 큰 값이 남는다.
  [림 함수](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ToonLighting.hlsl#L284-L323)는 밝은 면과 어두운 면의 두 림 또는 화면 깊이 경로를 선택한다.
- [LitToon 외곽선](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/LitToonOutlinePass.hlsl#L27-L77)은 `texcoord7` 평활 법선, 정점색 G 폭, R 깊이 오프셋을 쓴다.
  [Plana의 확장](../../engine/render/shaders/PbrLit.slang#L186-L231)은 팔면체 인코딩 법선과 정점색 A 폭을 사용한다.
  여기서 정점색 G 규약을 5절의 HDRPToon 경로에 적용하면 잘못된 에셋 진단을 내리게 된다.

## 7. Plana에서 재현할 최소 실험

아래는 Slang 구현 전 검증용 의사코드다.
깊이 인코딩과 비어 있는 픽셀을 명시하고 Plana의 기존 램프와 연결한다.

```text
q ← 얼굴 픽셀 + 화면에 투영한 광원 단위 방향 × 거리별 폭
화면 밖이거나 q에 머리카락이 없으면 기존 가시성 유지
같은 좌표계의 깊이로 얼굴과 q의 가림 표면을 비교
가려졌으면 첫 번째 명암 입력만 낮춤
두 번째 명암 입력은 선택한 확산 법선과 광원으로 평가
```

| 실험 | 고정 조건과 조작 | 관측할 값 |
|---|---|---|
| 마스크 기록 | 한 픽셀에 서로 다른 깊이의 카드 두 장을 순서를 바꿔 그림 | 저장값, 블렌드 상태, 순서 의존성 |
| 얼굴 명암 | 조명과 포즈를 고정하고 앞머리만 이동 | 첫 경계가 바뀔 때 두 번째 마스크가 일정한지 |
| 머리 반사 | 헤어 마스크 채널을 하나씩 변경하고 카메라를 한 바퀴 회전 | 띠 중심·폭, 반복 경계의 불연속, 극점의 비유한 값 |
| 선 품질 | 같은 턱과 목 접점에서 전역 굵기, 국소 깊이, 후처리를 각각 비교 | 선 단절 길이, 관통 픽셀, TAA 전후 잔상 |

1920×1080 단일 샘플 R32 타깃의 순수 픽셀 저장량은 8,294,400바이트, 약 7.91 MiB다.
이 수치는 임시 색상 타깃, 정렬, MSAA, 실제 메모리 트래픽을 포함하지 않는다.
장면 깊이만으로 문제가 재현되지 않는다면 추가 타깃을 만들 이유가 약하다.
헤어만 선별할 때의 이득은 [StarRailNPRShader](STARRAIL_NPR_SHADER_RESEARCH.md)의 깊이 전용 방식과 같은 장면에서 비교할 수 있다.

## 8. 출처 범위

[루트 LICENSE](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/LICENSE)는 MIT다.
이 보고서는 `Runtime`의 자체 파일과 `UnityChanToonShaderVer2_Project` 하위의 코드를 경로로 구별했다.
루트 표기를 외부 패키지, 샘플 모델, 텍스처에 일괄 적용하지 않았다.
원본 프로젝트의 [시연 링크 모음](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/README.md)은 결과 예시이며 본문의 수치 검증 자료로 사용하지 않았다.
