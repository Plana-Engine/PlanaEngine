# JTRP의 외곽선과 얼굴 마스크 분석

Jason Ma의 [JTRP 06155794](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/README.md)와 PlanaEngine `babe30c2`를 비교했다.
Unity HDRP의 C# 패스와 HLSL을 정적으로 읽었으며 영상 품질과 GPU 시간은 측정하지 않았다.

**먼저 비교할 항목은 외곽선의 국소 깊이 조절이다.**
Plana에도 이미 용접한 외곽선 법선, 정점별 굵기, 거리 감쇠가 있다.
턱선 일부만 목에 묻히는 장면이라면 굵기를 키우기 전에 그 구간의 깊이만 조절할 수 있는지 시험할 가치가 있다.

## 1. 얼굴보다 먼저 그리는 정보

[CustomPassJTRP.cs의 초기화](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/RenderPipeline/CustomPassJTRP.cs#L39-L55)와 [실행부](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/RenderPipeline/CustomPassJTRP.cs#L98-L165)를 따라가면 다음 순서다.

| 단계 | 읽고 쓰는 값 | 해석할 때 주의할 점 |
|---|---|---|
| 마스크 | `R32_SFloat` 버퍼를 검정으로 지우고 `JTRPMask` 태그가 있는 패스를 그림 | 주석은 머리카락 정점색을 언급하지만 Hair 레이어 필터는 주석 처리돼 있다 |
| 얼굴 | 기존 타깃을 복구하고 마스크를 전역 텍스처로 바인딩한 뒤 `JTRPFace` 목록을 그림 | 두 목록 모두 전체 큐를 허용하므로 실제 참여 범위는 셰이더 태그를 확인해야 한다 |
| 추가 외곽선 | 후처리 옵션은 임시 색상 타깃과 카메라 깊이를 쓰며 지오메트리 옵션에는 별도 깊이 경로가 있다 | 후면 확장 옵션은 전역 값으로 전달된다 |

단일 채널 마스크가 있다는 사실만으로 픽셀마다 머리카락 깊이나 캐릭터 소유자를 복원할 수 있다고 결론 내릴 수 없다.
[StarRailNPRShader의 헤어 깊이 패스](STARRAIL_NPR_SHADER_RESEARCH.md)는 깊이 비교에 필요한 값을 별도로 기록한다.
두 방식의 차이는 가림 물체의 종류만 필요한지, 얼굴과의 전후 관계까지 필요한지에 있다.

## 2. 선의 방향, 굵기, 깊이, 색을 분리하는 방식

[LitToonOutlinePass.hlsl](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/LitToonOutlinePass.hlsl#L27-L77)의 캐릭터 경로와 [Plana 정점 처리](../../engine/render/shaders/PbrLit.slang#L186-L231), [선 색상 처리](../../engine/render/shaders/PbrLit.slang#L873-L892)를 대조했다.

| 제어 대상 | JTRP | Plana |
|---|---|---|
| 확장 방향 | 원본 법선 또는 `texcoord7`에서 접선 기저로 복원한 평활 법선 | 기본 법선 또는 `Extra.CustomFlags`에 팔면체 인코딩한 법선 |
| 굵기 | 재질 폭과 정점색 G, 거리 함수의 곱 | 픽셀 폭을 월드 길이로 환산해 상한을 적용하고 재질 배율, 정점색 A, 거리 감쇠를 반영 |
| 깊이 | 정점색 R로 선형 시점 깊이 오프셋을 조절 | 전역 바이어스를 클립 공간에서 적용 |
| 색상 | 선 색 맵에 광원색과 노출을 반영하고 원색 혼합과 채도를 조절 | 전역 선 색과 재질 선 색을 재질 알파로 혼합 |

두 엔진에서 같은 정점색을 그대로 쓰면 붓 터치의 의미가 달라진다.
예를 들어 G가 0이고 A가 1인 정점은 JTRP에서 확장이 사라져도 Plana에서는 굵기가 유지된다.
Plana의 기존 알파 규약을 유지하고 추가 제어가 실제로 필요한지부터 확인하는 편이 낫다.

## 3. 면의 명암과 선의 관계

[ToonLighting.hlsl](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/Runtime/Shaders/Character/ToonLighting.hlsl#L55-L107)은 확산광에 쓰는 법선을 혼합한 뒤 별도의 두 번째 명암 경계와 페더를 계산한다.
고정 그림자와 조명에 따라 달라지는 그림자를 결합하고 두 번째 색 기여를 더한다.
반면 [Plana의 램프](../../engine/render/shaders/ToonShading.slang#L158-L185)는 가시성을 램프 좌표에 반영하고 아틀라스에서 색과 밝은 면의 가중치를 얻는다.
같은 좌표로 움직이는 두 색 띠는 램프만으로 먼저 시험할 수 있다.
광원이 돌아도 고정해야 할 눈가 음영이 있다면 독립 마스크의 필요성을 따로 평가해야 한다.

## 4. 검증 제안

1. 동일한 모델, 카메라, 노출로 턱과 목이 겹치는 옆얼굴, 소매와 몸통이 맞닿는 포즈를 준비한다.
2. 기존 설정, 굵기만 바꾼 경우, 국소 깊이만 바꾼 경우를 같은 시점에서 비교한다.
   선이 끊긴 픽셀 길이와 반대편 면을 뚫고 나온 픽셀 수를 따로 센다.
3. 고개를 돌리며 TAA를 켜고 끈 영상을 비교한다.
   정지 상태에서 문제가 없고 움직일 때만 잔상이 생기면 현재와 이전 정점의 확장량 및 속도 출력을 먼저 점검한다.
4. 기존 굵기 조절로 같은 결과가 나오면 새 정점 채널을 추가할 이유가 약하다.
   새 데이터가 필요하다면 [기존 쿠커 테스트](../../tests/render/TestCharacterRender.cpp#L460)에 이음새와 채널 보존 사례를 추가하는 방안을 검토한다.

## 5. 출처 범위

루트 [LICENSE](https://github.com/JasonMa0012/JTRP/blob/061557941f802d468d63b8f5aa972b63f7409e5b/LICENSE)는 MIT다.
분석한 `Runtime/Shaders/Character` 경로와 저장소에 함께 있는 UnityChanToonShader 계열은 구분했다.
루트 표기만으로 외부 패키지와 시연 모델의 재사용 조건까지 판단하지 않았다.
