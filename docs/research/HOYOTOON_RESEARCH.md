# HoyoToon의 재질 영역, 램프, 블룸 분석

[HoyoToon d9e5ca2f](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/README.md)에서 Unity Built-in 기반 원신 계열과 스타레일 계열 셰이더, 공통 후처리를 분석했다.
비교 기준은 PlanaEngine `babe30c2`다.
여기서 게임 이름은 저장소 안의 구현 경로를 뜻한다.
원작 소스와의 일치도, 각 분기의 실제 실행 빈도, GPU 시간은 확인하지 않았다.

**Plana에서 먼저 시험할 것은 한 재질 안의 천과 금속 장식을 서로 다른 영역으로 지정하는 방법이다.**
옷 전체가 하나의 부위 역할을 가져도 금속 테두리는 천과 다른 반사 폭과 림 색이 필요할 수 있다.
이미 별도 재질로 분리된 모델과 한 장의 텍스처에 여러 표면이 섞인 모델을 구별해야 이 방식의 이득을 판단할 수 있다.

## 1. 같은 이름의 라이트맵이 전달하는 서로 다른 정보

여기서 라이트맵은 재질 제어용 채널을 묶은 텍스처다.
두 경로에서 어떤 값이 어디에 전달되는지 비교했다.

| 항목 | 원신 계열 | 스타레일 계열 |
|---|---|---|
| 영역 선택 | 라이트맵 알파를 `materialID` 함수에 전달 | 알파를 8개 구간으로 양자화한 값에서 램프 행과 재질 영역을 구함 |
| 명암과 반사 | G와 정점색 등을 그림자 함수에, R과 B를 반사 함수에 전달 | 영역별 배열이나 재질 값 LUT에서 반사 색과 형상을 선택 |
| 추가 제어 | 눈 발광 옵션에서도 G를 읽음 | 림 깊이 기여를 R로 조절할 수 있고 영역마다 림 색을 선택 |

근거는 [원신 입력과 ID](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-program.hlsl#L520-L530), [그림자와 반사 호출](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-program.hlsl#L735-L767), [스타레일 영역 선택](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L320-L377), [림 계산](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L450-L506)이다.
채널 이름만 보고 서로 다른 모델에 같은 디코더를 적용하면 눈 주변 마스크가 의도하지 않은 반사나 명암에 영향을 줄 수 있다.

## 2. 스타레일 계열의 두 가지 표 조회

**색 램프**는 연속적인 명암 위치와 이산적인 행을 결합한다.
영역 번호로 각 행의 중앙을 고르면 인접 행 사이의 혼합을 줄일 수 있다.

**재질 값 LUT**는 영역 번호와 속성 번호를 정수 좌표로 사용한다.
[행별 조회부](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L361-L377)에서 반사 색, 반사 파라미터, 테두리, 림, 림 그림자, 블룸에 해당하는 값을 읽는다.
`_UseMaterialValuesLUT`가 켜지면 [반사 파라미터](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L675-L690)에 별도 배율이 적용된다.
[블룸 선택부](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L830-L871)에서는 색과 강도를 서로 다른 행에서 가져온다.
따라서 텍스처 행의 이름을 보고 단위를 추측하기보다 최종 소비 위치까지 확인해야 한다.

### 경계에서 확인할 두 가지 오류

- 입력 알파는 선형 샘플링을 거친다.
  멀리 떨어진 영역 번호가 경계에서 섞이면 중간 번호의 엉뚱한 재질이 한 줄 나타날 수 있다.
  후단 LUT에서 정수 조회를 해도 앞단에서 섞인 ID는 복원되지 않는다.
- 분석한 식에서 알파가 정확히 1이면 양자화 결과는 8이다.
  실제 입력이 이 값을 허용하는지, 조회 대상의 크기와 후속 매핑이 어떤지는 에셋과 함께 확인해야 한다.
  이 산술 결과만으로 원 프로젝트의 렌더링 결함을 단정할 수 없다.

Plana에서 실험한다면 ID와 연속 마스크를 분리하고, ID의 점 샘플링과 축소 밉에서의 대표 영역 선택을 독립적으로 비교할 수 있다.
점 샘플링만으로 거리 변화에 따른 시간적 떨림까지 해결되지는 않는다.

## 3. 재질의 발광에서 화면 후처리까지

[캐릭터 색상 처리](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L830-L871)는 영역별 색과 강도를 `increase_bloom`에 전달한다.
[후처리 셰이더](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/Includes/BloomProgram.hlsl#L12-L87)에는 축소 사전 필터, 가로·세로 블러, A/B/C 단계의 블러 함수가 있다.
[합성과 톤 매핑](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/Includes/BloomProgram.hlsl#L123-L192)은 블룸을 합성하고 게임 유형에 따라 톤 매핑 함수를 선택하며 레이어 포함 여부로 적용 범위를 결정한다.
셰이더 함수 정의만으로 모든 카메라에서 모든 단계가 실행된다고 볼 수는 없다.

[Plana의 블룸](../../engine/render/shaders/Bloom.slang#L68-L81)은 밝기 임계값과 소프트 니를 사용한다.
금속 장식이 번져 보이면 먼저 블룸을 끈 HDR 결과에서 반사 폭과 밝기를 확인한다.
그다음 노출을 고정하고 블룸만 켜면 재질에서 생긴 과도한 하이라이트와 후처리에서 넓어진 빛을 분리할 수 있다.

## 4. Plana에서의 최소 비교 실험

[ToonShading.slang](../../engine/render/shaders/ToonShading.slang#L166-L185)은 부위 역할로 8행 아틀라스의 행을 고른다.
RGB는 그림자 색에, A는 밝은 면의 가중치에 쓰인다.
개별 재질 램프가 있으면 RGB만 교체되므로 램프 색을 바꿔도 밝은 면의 가중치가 함께 바뀌는 것은 아니다.
이 역할 번호와 HoyoToon에서 픽셀마다 선택하는 영역 번호는 범위가 비슷해도 의미가 다르다.

1. 같은 옷에 천과 금속 띠를 두고 재질을 둘로 나눈 기준 장면을 만든다.
   동일한 메시에서 한 재질과 영역 맵을 쓰는 실험 장면을 준비한다.
2. 광원을 회전해 천과 금속의 반사 폭, 림 색, 램프 경계를 비교한다.
   얼굴과 머리카락의 기존 역할 분기가 유지되는지도 확인한다.
3. 인접 영역을 가장 먼 두 번호로 지정하고 카메라를 후퇴시킨다.
   중간 ID 픽셀 수와 프레임 간 영역 변경률을 기록한다.
   알파 0과 1, 각 구간 경계의 양쪽 값도 포함한다.
4. 두 장면의 드로 수, 텍스처 메모리, GPU 시간을 비교한다.
   재질 분리만으로 품질과 비용이 비슷하면 영역 맵을 추가할 근거가 약하다.

## 5. 출처 범위

[README의 Rules](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/README.md#L65-L67)에서 연결하는 [루트 LICENSE](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/LICENSE)는 GNU GPL 버전 3 본문이다.
해당 커밋에서 두 이름이 서로 다른 라이선스 문서를 가리킨다는 근거는 찾지 못했다.
셰이더의 출처 표기와 별도로 게임 모델 및 텍스처의 이용 조건은 따로 확인해야 한다.
얼굴 가림 문제는 [StarRailNPRShader](STARRAIL_NPR_SHADER_RESEARCH.md), 선의 기하학적 제어는 [JTRP](JTRP_RESEARCH.md) 보고서에서 다룬다.
