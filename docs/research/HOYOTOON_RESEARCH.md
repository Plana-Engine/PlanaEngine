# HoyoToon 심층 분석 — 다섯 게임 계열의 재질 해석과 합성 순서

**결론**　HoyoToon에서 재사용 가치가 가장 큰 설계는 원본 채널 해석, 명암을 결정하는 신호, 마지막 화면 합성을 따로 추적할 수 있다는 점이다.
가령 텍스처 알파 0.8은 원신 계열의 조건부 재질 5, 스타레일 계열의 재질 6으로 해석될 수 있다.
젠레스 존 제로 계열에서는 아예 다른 텍스처의 R이 영역을 결정한다.
Plana로 옮길 때에는 입력의 의미를 먼저 확정해야 동일한 조명 함수로 비교할 수 있다.

[HoyoToon d9e5ca2f](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/README.md)의 Unity Built-in용 캐릭터 셰이더 여섯 개와 후처리 C#·HLSL을 PlanaEngine `70601182`(C++로 만들던 때)와 대조했다.
붕괴3rd는 초기 계열과 Part 2가 따로 있다.
게임명은 저장소의 분류를 따른다.
원작 셰이더의 내부 동작이나 동일한 화질을 입증하는 자료는 아니다.
이 보고서의 수치 예시는 소스에 근거한 계산이며 캡처나 GPU 실측값은 없다.

## 1. 패스 구조와 읽는 순서

각 ShaderLab의 `Name`, `#pragma fragment`, 포함 파일, 깊이·블렌드·스텐실 상태를 먼저 조사했다.
같은 프래그먼트 함수를 여러 패스가 공유하므로 이름만으로 결과를 판단하면 안 된다.
특히 아래의 숫자는 ShaderLab에 선언된 패스 수다.
카메라의 조명, 큐, 재질 키워드와 컬링 결과에 따라 프레임당 드로 수는 달라진다.

| 계열과 진입점 | 수 | 선언 순서와 주목할 상태 |
|---|---:|---|
| [원신](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/HoyoToonGenshin.shader#L1187-L1345) | 7 | 머리 그림자 → 기본 → 스텐실 → 추가광 → 선 → 그림자 → Nyx 선, 추가광은 깊이 쓰기 없이 One/One |
| [붕괴3rd](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/HoyoToonHonkaiImpact.shader#L312-L424) | 4 | 기본 → 스텐실 → 추가광 → 선, 공유 `ps_model`과 별도 `ps_edge` |
| [붕괴3rd Part 2](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/HoyoToonHonkaiImpactPart2.shader#L356-L510) | 6 | 동일 이름의 기본·가산 패스 → X-RAY → 가산 조명 → 선 → 그림자, A/B 스텐실 설정이 다름 |
| [스타레일](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/HoyoToonStarRail.shader#L816-L959) | 6 | 헤어 그림자 → 기본 → 눈 스텐실 → 가산광 → 선 → 그림자, 선은 깊이 쓰기와 Less 검사 |
| [명조](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/HoyoToonWutheringWaves.shader#L395-L503) | 5 | 스텐실 그림자 → 캐릭터 → 스텐실 → 가산광 → 선, 그림자의 ZTest와 ZWrite는 재질 값 |
| [젠레스 존 제로](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/HoyoToonZenlessZoneZero.shader#L464-L565) | 5 | 캐릭터 → 스텐실 → 가산광 → 선 → 그림자, 기본과 스텐실의 블렌드 인자가 독립적 |

여러 패스가 `_StencilCompA`, `_StencilCompB` 같은 재질 속성을 사용한다.
따라서 패스 선언만 읽고 모든 모델에서 눈 비트가 같다고 가정할 수 없다.
재현하려면 머티리얼 인스턴스의 최종 값, 키워드, 렌더 큐까지 함께 기록한다.
고정 비트로 눈을 판정하는 [StarRailNPRShader](STARRAIL_NPR_SHADER_RESEARCH.md)와 중요한 차이다.

## 2. 원신 계열 — 재질 번호와 밤낮 램프

### 2.1 구간의 순서가 결과를 바꾼다

[materialID](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-common.hlsl#L1-L12)는 1부터 시작해 활성화된 재질의 범위를 차례로 검사한다.
모든 슬롯이 켜져 있을 때 결과는 다음과 같다.

| LightMap A | 최종 번호 | 경계에서의 이유 |
|---|---:|---|
| `[0, 0.2)` | 1 | 다른 조건이 없어 기본값 |
| `[0.2, 0.4]` | 4 | 0.4에서는 3의 결과를 4가 덮음 |
| `(0.4, 0.6)` | 3 | 가운데 구간 |
| `[0.6, 0.8]` | 5 | 0.6의 3과 0.8의 2를 마지막 조건이 덮음 |
| `(0.8, 1]` | 2 | 높은 구간 |

재질 5를 끄면 0.8은 2, 0.6은 3으로 돌아간다.
이것은 텍스처만으로 재질을 확정할 수 없는 예다.
채널을 정수 인덱스로 미리 변환한다면 슬롯 활성화 상태도 같은 입력에 포함해야 한다.

### 2.2 픽셀의 색이 형성되는 순서

[입력과 재질 선택](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-program.hlsl#L520-L530), [그림자·반사·금속](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-program.hlsl#L728-L776), [색과 발광](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-program.hlsl#L840-L934)을 따라가면 다음과 같다.

1. 기본색의 A는 선택 모드에 따라 1로 대체되거나 알파 클립 또는 볼 색 혼합에 쓰인다.
   발광은 별도 텍스처 R로도 선택한다.
   눈 발광 옵션은 라이트맵 G가 0.95보다 큰지를 추가로 본다.
2. [그림자 함수](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-common.hlsl#L574-L640)는 라이트맵 G, 정점 R과 G, 사용자 AO, 실제 그림자, 법선과 조명의 내적을 받는다.
   램프 방식과 전이 함수 방식을 고를 수 있다.
   G가 0.8보다 크면 캐스트 그림자 입력을 1로 돌리는 분기가 있어 밝은 영역을 보호할 수 있다.
3. 램프를 쓰면 `i=max(ID−1,0)`에 대해 낮 행은 `0.95−0.1i`, 밤 행은 `0.45−0.1i`다.
   두 샘플은 가로 명암 좌표를 공유하고 밤낮 계수로 섞인다.
   예를 들어 재질 4는 V가 각각 0.65와 0.15다.
   시간대가 바뀌어도 명암 경계를 고정한 채 그림자색만 달리할 수 있다.
4. [반사](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-common.hlsl#L712-L739)는 `p=max(N·H,0.001)^n`이 `1.015−B`를 넘을 때만 기여한다.
   R은 강도에 관여하지만 R이 0.90을 넘으면 호출부에서 일반 반사를 0으로 만들어 금속 처리와 겹치지 않게 한다.
   금속 분기는 별도의 재질·스타킹 조건을 추가로 본다.
5. 기본색에 음영색을 곱하고 반사와 림을 더한 뒤 일반 발광과 눈 발광을 서로 다른 마스크로 혼합한다.
   [외곽선](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-program.hlsl#L1045-L1090)은 영역별 색과 어둡게 만든 기본색을 섞으며 발광이 선의 결과에도 개입할 수 있다.

[얼굴 SDF](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Genshin%20Impact/Includes/HoyoToonGenshin-common.hlsl#L430-L460)는 좌우 UV와 얼굴 맵 A를 사용하고 회전 오프셋과 부드러움을 적용한다.
`_UseFaceBlueAsAO`라는 이름의 옵션은 이 구현에서 **라이트맵 B**를 읽는다.
얼굴 텍스처 B라고 가정하면 일반 반사 경계의 오류와 얼굴 AO 오류를 구분하기 어렵다.

**대조 실험**　영역 번호를 표시한 띠와 동일한 기본색을 준비한다.
A의 네 경계에 대해 바로 아래, 경계, 바로 위를 검사하고 슬롯 5를 켰다 끈다.
다음에는 R만 0.89와 0.91로 바꿔 일반 반사 소실과 금속 경로 활성화를 분리해서 본다.

## 3. 붕괴3rd — 세대에 따라 달라지는 반사와 표정

### 3.1 초기 구현의 계단형 명암

[주 프로그램](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/HoyoToonHonkaiImpact-Program.hlsl#L134-L212)은 라이트맵 G와 정점 R로 음영을 만들고 A로 색 묶음을 찾는다.
얼굴 변형은 양쪽 UV에서 얼굴 맵 A를 읽어 전용 함수에 넘긴다.
[공유 함수](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/HoyoToonHonkaiImpact-Common.hlsl#L29-L54)의 일반 몸체 식에서 `a=G×정점R`이고 두 입력이 0~1일 때 중간값은 아래와 같다.
호출부에서 `h=min(0.4975×(N·L)+0.5,1)`로 변환하므로 함수 인자 이름 `ndotl`을 원래 내적으로 읽으면 경계 위치가 달라진다.

```text
a ≤ 0.5 이면 u = 1.25a − 0.125
a > 0.5 이면 u = 1.20a − 0.10
s = max(floor((u + h) × LightArea + 0.5), 0)
음영 배율 = min(s + 재질 그림자색, 1)
```

두 식은 0.5에서 0.5로 만난다.
불연속은 뒤의 내림 단계에서 발생한다.
예를 들어 LightArea를 1, a를 0.1로 두면 `N·L`이 −0.01에서 0.01로 바뀔 때 s는 0에서 1로 바뀐다.
작은 노멀 변화가 경계 떨림을 만들 수 있는 구간이다.

반사는 `max(N·H,0)^n > 1−B`일 때 R과 반사색을 쓰는 계단형이다.
통과 후에도 p를 곱하는 원신 구현과 달리 이 분기에는 영역 안의 밝기가 일정한 구간이 생긴다.
일부 변형은 반사를 다시 0으로 만든다.

### 3.2 얼굴과 눈, 추가광

[표정과 눈 합성](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/HoyoToonHonkaiImpact-Program.hlsl#L222-L288)은 기본색 A의 발광 임계값 0.45와 표정 텍스처를 구분한다.
표정 R의 볼 색은 강도를 곱한 뒤 제곱하고 G와 B는 각각 별도 그림자를 선택한다.
A는 반전한 뒤 제곱해 세 번째 음영 강도로 사용한다.
이 색들은 연속해서 곱해진 뒤 눈 효과 텍스처의 알파로 동공 효과가 보간된다.
겹친 표정이 너무 어두워질 때는 각 곱셈 전후의 값을 기록해야 한다.
[마지막 분기](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/HoyoToonHonkaiImpact-Program.hlsl#L299-L327)에는 주변광과 프로브 기여, 디졸브, 추가 방향광 출력을 0으로 만드는 경우가 따로 있다.

### 3.3 Part 2의 재질별 경로

[Part 2 픽셀 처리](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/Part2-program.hlsl#L52-L170)는 몸체·얼굴·헤어 각각의 음영 영역을 계산한다.
`A+0.1≥금속 임계값`으로 영역을 정한 뒤 금속 램프의 사용 여부와 결합한다.
스타킹이 활성화되고 R이 0.1 이하인 곳에서는 몸체 명암의 입력을 바꾸며 비금속 영역에 별도 직물 처리를 적용한다.

[헤어 반사](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/Part2-common.hlsl#L335-L374)는 지터 맵 R, 반사 마스크, 가로 위치에 따른 띠 패턴을 샘플한다.
부접선과 시선·광원 관계를 이용한 방향성 반사에 띠의 불규칙성을 얹는다.
머리 전체의 타원체 방향을 쓰는 [JTRP](JTRP_RESEARCH.md)와 비교하면 가닥 UV 품질에 민감할 것으로 예상된다.
확인은 동일한 표면에서 UV만 뒤집은 좌우 가닥을 만들고 반사 위치와 폭을 비교하는 방식이 적절하다.

최종 단계에서 표면색에 채널마다 다른 계수를 곱한 뒤 반사를 더하고, 표정과 발광·림을 거쳐 조명색을 곱한다.
따라서 같은 발광색도 주변광과 주광의 영향을 받을 수 있다.
[디버그 분기](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Impact/Includes/Part2-program.hlsl#L178-L250)에서 라이트맵과 얼굴 맵 채널을 따로 확인할 수 있다.
초기 구현의 단일 마스크 임계값을 그대로 가져오면 이 경로의 금속·직물·헤어 차이를 재현하기 어렵다.

## 4. 스타레일 계열 — 영역별 LUT와 합성 순서

### 4.1 같은 알파에서 나온 세 주소

[입력과 표 조회](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L320-L378)에서 `k=floor(8A)`, 램프 세로 좌표는 `(k+0.5)/8`이다.
세 번째 값인 [curr_region](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-common.hlsl#L73-L99)은 구간을 다시 판정하며 헤어이면 0을 반환한다.
이 셋은 각각 원본 테이블 주소, 필터링하는 램프 좌표, 파라미터 배열 위치로 소비된다.

| 입력 예시 | k | 램프 V | 일반 영역 / 헤어 영역 |
|---|---:|---:|---|
| 0.00 | 0 | 0.0625 | 0 / 0 |
| 0.50 | 4 | 0.5625 | 4 / 0 |
| 0.99 | 7 | 0.9375 | 7 / 0 |
| 1.00 | 8 | 1.0625 | 0 / 0 |

마지막 행에서 배열용 영역이 0으로 돌아가도 원시 정수 좌표가 8이라는 사실은 바뀌지 않는다.
8열짜리 입력을 가정한다면 범위를 벗어난다.
실제 LUT 크기와 에셋의 인코딩 범위를 확인하기 전에는 화면 오류로 단정하지 않는다.
선형 필터가 번호 0과 7을 반쯤 섞으면 중간 번호가 선택될 수 있다.
주소 계산 후의 정수 `Load`로는 이 문제를 해결할 수 없다.

### 4.2 LUT의 행과 실제 소비자

| 행 | 읽은 정보 | 확인할 변환 |
|---:|---|---|
| 0, 1 | 반사색과 집중도·거칠기·강도 | [반사 적용부](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L680-L695)는 세 값을 각각 10, 2, 2배 하고 얼굴의 반사색을 0으로 만듦 |
| 2, 3 | 에지색과 림색 변수 | 읽기 선언과 실제로 선택된 재질 분기의 소비를 구분해야 함 |
| 4 | 림의 형태와 부드러움 등 | [림 설정](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L450-L506)은 성분을 YXZ 순으로 재배치해 배열의 YZW에 기록 |
| 5, 6 | 림 그림자 색과 수치 | [림 그림자](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L764-L778) 외에 6행 Z가 블룸 강도에도 사용됨 |
| 7 | 블룸 색 | [블룸 선택](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L830-L841)에서 6행 Z와 함께 사용 |

`_UseMaterialValuesLUT`가 꺼지면 재질 배열과 개별 값을 사용하는 곳이 있다.
여덟 행의 읽기 표현식이 존재해도 변형별 최적화를 거친 실제 텍스처 명령 수는 컴파일 결과에서 확인해야 한다.
표의 저장 단위와 재질 UI에서 보이는 강도를 같은 값으로 취급하지 않는 것이 중요하다.

[직물 경로](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L699-L737)는 같은 `_StockRangeTex`를 두 좌표로 읽는다.
반복 UV의 B는 미세한 조직을 바꾸고 원래 UV의 R은 영역과 어두운 가장자리, G는 밝은 성분을 조절한다.
[기본색 선택](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L844-L850)에서 이 결과를 대입한 다음 명암을 곱한다.
원거리에서 직물만 반짝이면 영역 경계와 반복 B를 따로 상수로 바꿔 어느 샘플이 원인인지 구분할 수 있다.

### 4.3 음영과 림의 극성

[shadow_rate](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-common.hlsl#L102-L145)에서 주광 내적을 0~1로 옮긴 값에 캐스트 가시성을 곱한다.
그 값과 라이트맵 G, 정점 R의 곱을 4배 해 1로 제한한다.
기본 패스는 최소 0.001, 배율 0.85, 오프셋 0.15를 적용하고 설정된 경계를 넘으면 0.99를 쓴다.
추가광 경로는 대신 0.5~1에 걸친 완만한 전이를 사용한다.

[몸체 램프](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L570-L595)는 따뜻한 맵과 차가운 맵을 모두 참조하지만 이 지점의 보간 가중치는 0이다.
이 보간식에는 따뜻한 맵만 기여한다.
반대로 [stalomeow의 공유 함수](https://github.com/stalomeow/StarRailNPRShader/blob/bf44567f389834b8be5e3095e5ff507caa8764fb/Shaders/Character/Shared/CharRenderingHelpers.hlsl#L185-L189)는 가중치를 입력으로 받는다.
두 맵을 순수 빨강과 파랑으로 바꾸고 후처리를 끄면 차이를 분리할 수 있다.

얼굴은 머리 정면·오른쪽과 광원의 XZ 내적을 쓰며 오른쪽 내적이 양수인 경우 원래 UV를 유지한다.
머리의 위쪽 평면으로 광원을 다시 투영하는 구현과 달라 고개를 기울일 때 차이가 날 수 있다.
머리와 광원을 동일한 회전으로 함께 돌려 상대 방향이 유지될 때도 경계가 바뀌는지 확인한다.

[최종 합성](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-program.hlsl#L850-L873)에서 명암 곱 → 반사 덧셈 → 선택적 색상 이동 → 발광 → 비얼굴 림 → 림 그림자 곱 → 특수 효과와 블룸 보정으로 진행된다.
림 수식 `mix(C−R,C+R,t)`는 `C+(2t−1)R`로 정리된다.
같은 R로 t를 0, 0.5, 1로 바꾸면 각각 어두운 선, 영향 없음, 밝은 선이 된다.
[재질 블룸](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Honkai%20Star%20Rail/Includes/HoyoToonStarRail-common.hlsl#L835-L842)은 `C×(1+블룸색×강도)`다.
완전히 검은 영역은 이 식만으로 빛나지 않는다.

## 5. 명조 계열 — 재질 유형과 표면 분류의 결합

[입력 해석](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-program.hlsl#L109-L158)에는 메인 색 외에 `_TypeMask`, `_MaskTex`, `_Normal_Roughness_Metallic`, `_Mask`가 있다.
이름이 비슷한 두 마스크를 합쳐 읽으면 스텐실과 조명 제어를 혼동한다.

| 입력 | 확인한 사용 |
|---|---|
| `_MainTex.a` 또는 `_MaskTex.g` | `_UseMainTexA`에 따른 그림자 마스크 선택 |
| `_TypeMask.r` 또는 정점 R | [skin_type](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-common.hlsl#L53-L71)의 구간 분류, 머리카락과 앞머리는 TypeMask R을 정점 R로 덮음 |
| `_TypeMask.g/b` | 얼굴 및 몸체 함수에 서로 다른 인자로 전달 |
| `_Normal_Roughness_Metallic.rg` | 선택적 노멀 반전과 복원 |
| 같은 텍스처 B/A | `spec=(B,A,A)`를 만든 뒤 반사 지수와 색, 감쇠에 사용 |
| `_Mask.r` | 스텐실용 출력 후보, 재질 경로가 다시 정할 수 있음 |

[유형별 분기](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-program.hlsl#L169-L218)는 0 몸체, 1 얼굴, 2 눈, 3·4 머리와 앞머리, 5 유리, 6 특수 표식을 구분한다.
몸체는 직물 옵션과 분류 결과에 따라 일반 경로와 방향성 직물 경로로 나뉜다.
눈 함수는 색과 스텐실 마스크, 발광을 함께 갱신한다.
헤어는 기본색 A를 스텐실 마스크로 사용하고 별도 반사를 계산한다.
**유리 분기에는 함수 호출 직후 `clip(−1)`이 있다.**
이 분기에 도달한 픽셀은 폐기되므로 완성된 유리 렌더링 사례로 인용할 수 없다.

[일반 몸체 함수](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-common.hlsl#L607-L633)는 첫 반사에 두 번째 반사의 경계 통과 여부를 0 또는 0.25로 더한다.
결과를 제한한 뒤 표면색의 거듭제곱으로 틴트하고 MatCap을 기본색에 반영한다.
호출부는 일반 경로의 반사를 `1−A`로 추가 감쇠한다.
[직물과 헤어](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-common.hlsl#L634-L678)는 다른 입력을 사용하므로 같은 마스크를 넣어도 반응이 같지 않다.

[기본 패스 합성](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-program.hlsl#L220-L266)을 간략히 쓰면 `(색+림)×mix(그림자색,1,밝은 영역)+반사+발광`이다.
림은 그림자색에 물들고 이후에 더한 반사는 그 곱셈을 피한다.
선택적 톤 매핑이 광원색과 GI 적용보다 앞에 있으므로 화면 후처리까지 켠 비교에서는 두 단계의 곡선을 분리해야 한다.

**대조 실험**　광원을 고정하고 B·A 각각을 따로 변화시키며 디버그 반사와 최종색을 캡처한다.
다음에는 반사만 끄고 그림자 경계를 움직여 림이 그림자와 함께 어두워지는지 확인한다.
[스텐실 그림자](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Wuthering%20Waves/Include/HoyoToonWutheringWaves-program.hlsl#L342-L362)는 얼굴 그림자 판정과 지정한 램프 한 점으로 헤어 그림자색을 만들므로 일반 몸체 램프와 같은 색을 기대하면 안 된다.

## 6. 젠레스 존 제로 계열 — 데이터 버전과 레이어 순서

[입력 블록](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-program.hlsl#L70-L90)에는 세 장의 제어 텍스처와 구버전 변환이 있다.
원본 데이터가 신형인지 구형인지 정하지 않으면 투명도·발광·매끄러움이 동시에 틀릴 수 있다.

| 의미 | 기본 입력 | `_LegacyOtherData` 활성화 시 |
|---|---|---|
| 일반 표면 노멀 입력 | LightTex RG | 유지 |
| 몸체 명암 편향 | LightTex B | 유지 |
| 재질 판정·금속성·반사 마스크 | OtherDataTex RGB | 유지 |
| 투명도 | OtherDataTex2 R | MainTex A |
| 매끄러움 | OtherDataTex2 G | LightTex A |
| 발광 입력 | OtherDataTex2 B | OtherDataTex A |

[일반 반사](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-common.hlsl#L211-L228)는 OtherData G에 금속성 배율을 곱하고 B와 두 번째 데이터의 G를 각각 읽는다.
[얼굴 판정](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-common.hlsl#L579-L590)은 같은 LightTex의 R을 0.1~1 범위로 바꿔 경계 함수에 넣고 A를 AO로 읽는다.
특정 얼굴 플래그가 낮으면 AO를 1로 고정한다.
얼굴의 R을 일반 표면의 노멀 X와 동일하게 전처리하면 얼굴의 명암 정보가 훼손될 수 있다.

[합성부](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-program.hlsl#L139-L235)의 순서는 다음과 같다.

1. 얼굴과 몸체를 나누고 몸체에서만 선택적으로 세부 노멀과 실시간 그림자를 반영한다.
   몸체 경계에 [LightTex B](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-common.hlsl#L606-L652)가 들어간다.
2. 기본색과 그림자를 결합하고, 피부로 판정된 반사는 0.1배로 줄인다.
   MatCap 처리 뒤 얼굴 이외에 반사를 더하고 재질색을 곱한다.
3. 시선·법선 림과 [화면 깊이 림](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-common.hlsl#L939-L966)을 곱한다.
   후자는 카메라 깊이와 이동 깊이를 읽는다.
   그 마스크를 2.5배로 제한한 뒤 림에 곱하므로 내부 곡면의 시선 림만으로는 외곽의 빛을 결정할 수 없다.
4. 선택적 색상 LUT와 환경광을 거친 뒤 [기본 발광](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/ZenlessZoneZero/Include/zzz-common.hlsl#L351-L366), 얼굴 강조, 선택적 두 번째 발광과 화면 이미지를 처리한다.
   스텐실 분기에서 알파는 별도의 최솟값을 가질 수 있다.

**대조 실험**　구형과 신형 입력에 동일한 의미의 상수 채널을 넣는다.
예를 들어 알파 0.25, 매끄러움 0.5, 발광 0.75를 대응 위치에 저장해 두 디코딩 결과를 비교한다.
그 뒤 얼굴에 한해서 LightTex A의 AO를 바꾸면 구버전에서 의미가 겹치는 채널이 드러난다.

## 7. 후처리의 실제 실행 경로

### 7.1 셰이더가 선언한 기능과 C#이 요청하는 작업

[명령 버퍼 생성과 설정](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Scripts/Post%20Processing/HoyoToonPostProcessing.cs#L220-L309)과 [후처리 패스 번호](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/HoyoToonPostBloom.shader#L24-L166)를 연결했다.
설정 함수가 정상적으로 끝나는 한 구성당 명시적인 Blit 호출은 14개다.
카메라 복사 두 번, 패스 1~10 각 한 번, 패스 11 두 번이다.
별도 [레이어 버퍼](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Scripts/Post%20Processing/HoyoToonPostProcessing.cs#L312-L355)의 렌더러 드로는 이 수에 포함되지 않는다.

| 단계 | 출력 타깃 | 해석 |
|---|---|---|
| 카메라 복사 | HDR, Original | 샤프닝용 색과 사전 필터 입력을 각각 보관 |
| 1 | PreFilter | 원본 해상도에서 임계값 처리 |
| 2~3 | BloomH, BloomV | 가로·세로 각각 1/4 해상도에서 두 방향 블러 |
| 4~9 | AH, AV, BH, BV, CH, CV | 각각 152×158로 할당한 중간 타깃 여섯 장 |
| 10 | MHYBloomTex | 원본 해상도 합성 |
| 11, 11 | FinalImage, CameraTarget | 두 번 같은 셰이더 인덱스를 넘김 |

0번 White Balance 패스는 이 목록에서 직접 호출되지 않는다.
[톤 매핑 함수](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/Includes/BloomProgram.hlsl#L138-L171)는 명시적으로 `_HDRTexture`와 `_MHYBloomTex`를 읽으므로 11번 호출이 두 번 있다고 입력 색에 같은 곡선이 두 번 누적된다고 단정할 수 없다.
GPU 캡처에서는 마지막 두 드로의 바인딩과 출력이 동일한지 확인한다.

### 7.2 세 가중치가 정말 다른 반경을 선택하는가

[ps_bloom_combined](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/Includes/BloomProgram.hlsl#L123-L136)에서 P를 사전 필터 결과, C를 마지막 세로 블러 결과로 두면 다음과 같다.

```text
합성색 = w₀ × P + (w₁ + w₂ + w₃) × C
```

즉 이 함수에 **동일한 P와 C를 공급하면** 뒤의 세 가중치 합이 같은 조합은 수학적으로 같은 결과를 낸다.
`(0,1,0,0)`과 `(0,0,0,1)`을 비교해 합성 패스만 캡처하면 확인할 수 있다.
이전 블러 단계가 C를 만드는 데 기여한다는 사실과 최종 합성에서 세 반경을 독립적으로 제어할 수 있는지는 별개다.

### 7.3 게임별 화면 변환

[C# 모드 매핑](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Scripts/Post%20Processing/HoyoToonPostProcessing.cs#L475-L481), [사전 필터](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/Includes/BloomCommon.hlsl#L12-L29), [곡선과 LUT](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/Shaders/Post%20Processing/Includes/BloomCommon.hlsl#L329-L403)를 함께 봐야 한다.

| 모드 | 사전 필터 | 톤 매핑 |
|---|---|---|
| 원신 | 임계값을 뺀 양수 부분에 배율 적용 | 블룸·노출 반영 후 선택적 유리함수 곡선과 디더, 선택적 화이트 밸런스 |
| 스타레일 | 채널별 `(1−RGB 설정)×임계값`을 뺌 | 블룸 추가 후 2D LUT에서 이웃한 두 슬라이스 보간 |
| 명조 | 원신과 같은 사전 필터 분기 | 스타레일과 같은 함수에 들어가되 LUT 세로 반전과 출력 제곱 적용 |

원신의 곡선은 `clamp((1.36x²+0.047x)/(0.93x²+0.56x+0.14),0,1)`이다.
디더 전 x가 1일 때 출력은 약 0.863이다.
스타레일과 명조는 같은 입력이라도 LUT와 공간 변환이 달라 결과가 달라질 수 있다.
붕괴3rd와 젠레스 존 제로에는 이 C# 열거형에서 전용 모드가 없다.

레이어 판정은 마지막에 R이 양수인지를 읽는다.
제외 영역에서 반환하는 `col`에도 이미 샤프닝과 비네트가 적용되며 원신 분기에서는 0.95배도 반영된다.
따라서 레이어 밖 픽셀이 원본과 동일한지 검사할 때는 마지막 분기와 첫 HDR 입력을 모두 캡처해야 한다.

### 7.4 저장량을 산출하는 방법

이 명령 버퍼는 해제 전에 전체 크기 다섯 장, 축소 두 장, 고정 크기 여섯 장을 요청한다.
1920×1080, 타깃당 8바이트/픽셀을 가정하면 다음과 같다.

```text
픽셀 수 = 5×1920×1080 + 2×480×270 + 6×152×158 = 10,771,296
총 바이트 = 10,771,296 × 8 = 86,170,368 ≈ 82.18 MiB
```

실제 코드는 `DefaultHDR` 형식을 선택한다.
위 추산은 8바이트라는 비교 조건 아래의 논리적 요청량이고 플랫폼 형식, 정렬, 타깃 재사용, 레이어 타깃, 실제 읽기 대역폭은 포함하지 않는다.
첫 최적화 후보는 고정 크기 블러 여섯 장보다 원본 해상도의 두 복사본과 마지막 두 합성의 중복 여부다.

## 8. PlanaEngine으로 가져갈 설계 가설

[Plana의 툰 램프](../../engine/render/shaders/ToonShading.slang#L166-L185)는 부위 역할로 8행 아틀라스를 선택한다.
RGB가 명암색, A가 밝은 면의 가중치이며 개별 램프를 쓰면 RGB만 덮어쓴다.
[반사와 MatCap](../../engine/render/shaders/ToonShading.slang#L223-L242)은 재질의 금속성과 역할을 보고, [블룸](../../engine/render/shaders/Bloom.slang#L68-L81)은 밝기 임계값과 소프트 니를 사용한다.
현재의 부위 역할을 픽셀 재질 ID로 치환하면 헤어와 얼굴의 분기까지 달라질 수 있다.

### 최소 실험용 데이터 흐름

```text
임포트 단계
  원본 선택 옵션과 채널 의미 확인
  이산 영역 번호와 연속 마스크를 분리
  경계값·색 공간·비어 있는 슬롯을 확인하고 테스트 입력 생성

Slang의 캐릭터 경로
  기존 부위 역할로 얼굴·머리·일반 표면 선택
  일반 표면에서만 영역 번호로 반사 폭·림 강도를 조회
  명암 좌표와 영역 행을 각각 구성해 색을 선택
  HDR 재질 출력 → 기존 블룸 → 기존 톤 매핑
```

UI에 게임별 호환 모드를 추가하기 전에 합성 테스트 패턴으로 입력 해석과 셰이딩을 분리할 수 있다.
예를 들어 A가 0.1과 0.9인 두 영역 사이에 밉을 만들면 평균 0.5가 생긴다.
스타레일의 양자화에서는 ID 0과 7 사이에 4가 끼어든다.
점 필터만 켜도 이미 평균화된 밉의 잘못된 ID는 남을 수 있다.
연속 마스크는 보간하고 이산 ID는 대표 영역을 선택한 밉과 비교한다.

| 연구 가설 | 대조군과 실험군 | 채택 전 확인할 값 |
|---|---|---|
| 한 재질 안에서 천과 금속을 구분할 가치가 있다 | 별도 재질 두 개와 한 재질+영역 맵 | 드로 수, 픽셀 비용, 중간 ID 발생률, 밉 경계 떨림 |
| 밝은 면과 어두운 림을 한 값으로 제어할 수 있다 | 고정 림과 `t=0,0.5,1` | 중립점에서 원색과 일치, 그림자 안의 색 손실 |
| 재질 발광과 화면 블룸을 분리할 수 있다 | 발광만, 블룸만, 둘 모두, 둘 모두 끔 | 블룸 전 HDR 최대값과 반경별 밝기 분포 |
| 복수 블러 가중치가 독립적이다 | 동일 합의 가중치를 번갈아 적용 | 최종 합성의 절대 차이와 사용된 입력 텍스처 |
| 게임마다 다른 색감의 원인을 구분할 수 있다 | 같은 조명·재질로 재질 LUT와 화면 LUT를 각각 켬 | 선형 HDR, 톤 매핑 직전, 최종 출력의 색 견본 |

## 9. 해석의 한계와 출처

[README의 Rules](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/README.md#L65-L67)가 연결하는 [라이선스 파일](https://github.com/Hoyotoon/HoyoToon/blob/d9e5ca2f312bf16fba89dee67d32c08b482dcda4/LICENSE)은 GPL v3 본문이다.
저장소 설명과 원작 게임의 실제 동작을 구분했으며 코드에 나온 모델, LUT와 텍스처의 이용 조건을 저장소 라이선스에서 추론하지 않았다.
문서의 범위는 캐릭터 공통 경로와 후처리다.
전용 파티클, 캐릭터별 특수 효과의 모든 변형과 에디터의 자동 설정은 포함하지 않았다.
