# 다른 엔진의 빛줄기(라이트 샤프트)·광원 처리 조사

기준: PlanaEngine `main` 8558760 · 관련: ROADMAP M8 첫 단계(무대 빔 방식 비교), `engine/render/shaders/Volumetrics.slang`, 프로젝트 파일 `reviews/M8_Beam_Compare.md`

> 이 문서는 **참고 자료**이고 결정 문서가 아니다.
> 빔 방식 결정은 ROADMAP과 M8 PR에서 한다.

## 0. 출처 표시

- **[공식]**: 엔진 제조사 문서·소스 코드, 또는 개발사 본인이 한 발표 자료(슬라이드·논문)를 직접 읽고 확인한 내용
- **[제3자]**: 기자 기사, 개인 블로그·요약, 커뮤니티 저장소 등 개발사가 아닌 쪽의 분석
- **[추정]**: 출처에 직접 쓰여 있지 않고 이 문서가 읽은 내용으로부터 추론한 것

## 1. 요약

| 엔진·게임 | 넓은 안개(헤이즈) | 얇은 빔·빛줄기 | 빔 속 그림자 | 광원별 조절 |
| --- | --- | --- | --- | --- |
| Unreal Engine 5 | 프러스텀 정렬 저해상도 볼륨(프록셀) + 강한 시간 재투영 [공식] | 별도 "Light Shafts"는 **방향광 전용 화면 공간 블러** [공식] | 볼륨 안개: 방향광 1개 + 점·스포트·렉트는 `Cast Volumetric Shadow` 켤 때(약 3배 비용) [공식] | `Volumetric Scattering Intensity` (0이면 제외) [공식] |
| Unity HDRP | 볼류메트릭 포그(그리드 크기 비공개), 이전 프레임 재사용 [공식] | 전용 빔 기능 문서 없음 | 문서에서 확인 못 함 | 문서에서 확인 못 함 |
| Unity URP | 확인한 공식 문서 없음. 커뮤니티 저장소로 따로 채움 [제3자] | — | — | — |
| Godot 4 | 프록셀 버퍼(Forward+ 전용), 시간 재투영 선택 [공식] | **레이저처럼 빠르고 작은 효과는 쿼드 메시 권장** [공식] | 광원의 그림자를 켜면 안개에도 반영 [공식] | `Volumetric Fog Energy` (0이면 계산에서 제외) [공식] |
| Bevy 0.18 | `FogVolume` 상자 안을 **픽셀마다 레이마치**(후처리) [공식 소스] | 같은 레이마치 | 방향광은 그림자맵, 점·스포트는 `VolumetricLight` 표시 광원만 [공식 소스] | `VolumetricLight` 마커 컴포넌트 [공식] |
| AC4 (Ubisoft, 2014) | 160×90×64(또는 128) 프록셀, 약 1.1ms [공식 발표] | 프록셀만. "고주파 형상 디테일이 빠진다" [공식 발표] | 태양만 그림자(ESM), 점광원은 그림자 없음 [공식 발표] | — |
| 원신 (miHoYo, Unity 자체 개조) | 클러스터에 맞춘 프록셀 레이마치, 1ms 미만 [공식 발표] | **태양 갓레이는 절반 해상도 별도 레이마치 패스** (복셀 해상도 부족 때문) [공식 발표] | 갓레이는 섀도 캐스케이드 최대 5개 샘플 [공식 발표] | 로컬 광원 투영 텍스처가 안개에 반영 [공식 발표] |
| NVIDIA Volumetric Lighting (GDC 2016) | — | 그림자맵으로 만든 광원 볼륨 메시 + **광원 종류별 해석적 적분** [공식 발표] | 메시가 그림자맵 깊이로 변형되어 날카로운 경계 [공식 발표] | — |

공통 흐름: **넓은 헤이즈는 저해상도 프록셀, 얇고 또렷한 빔은 별도 경로**로 나누는 곳이 많다(원신, Godot 권고, UE의 별도 Light Shafts).
이는 Plana M7의 "프록셀 + 빔 별도" 구조와 같다.

## 2. 엔진별 상세

### 2.1 Unreal Engine 5 (문서 버전 5.9 기준)

출처: [Volumetric Fog](https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-fog-in-unreal-engine), [Using Light Shafts](https://dev.epicgames.com/documentation/en-us/unreal-engine/using-light-shafts-in-unreal-engine)

- **방식** [공식]: Exponential Height Fog의 일부로, 카메라 프러스텀에 정렬된 "비교적 저해상도" 볼륨 텍스처에서 밀도와 라이팅을 계산한다.
  Z 슬라이스 수는 `r.VolumetricFog.GridSizeZ`, 해상도는 엔진 확장성의 Shadow 단계를 따르고 Low·Medium에서는 꺼진다.
- **광원별 설정** [공식]: 각 광원의 `Volumetric Scattering Intensity`(0이면 기여 없음), 고급 항목 `Cast Volumetric Shadow`.
  그림자를 켠 점·스포트 광원은 "약 3배 비싸다".
- **그림자 지원** [공식]: 방향광 1개(CSM·VSM·정적), 점·스포트·렉트는 개수 제한 없이 `Cast Volumetric Shadow`일 때.
  파티클 광원, MegaLights도 기여.
- **시간 필터** [공식]: 프레임마다 다른 서브 복셀 지터 + "강한 시간 재투영".
  빠르게 바뀌는 광원(손전등, 총구 섬광)은 **잔상 꼬리**가 남고, 권장 해결책은 그 광원의 산란 강도를 0으로 두는 것.
- **비용** [공식]: PS4 High 약 1ms, GTX 970 Epic(복셀 8배) 약 3ms.
- **알려진 제약** [공식]: IES 프로파일 미지원, 점·스포트의 Source Radius 미지원, 지수 안개와 블렌딩 불가 등.
- **Light Shafts(별도 기능)** [공식]: 방향광 전용.
  두 방식이 있다. ① Occlusion: 깊이로 만든 마스크를 태양 반대 방향으로 블러해 안개·대기를 가린다("안개만큼만 강하다"). ② Bloom: 태양 주변 씬 색을 방사형으로 블러한다.
  둘 다 화면 공간이고, 태양에서 90도로 멀어지면 사라진다.
  **스포트 무대 빔에는 쓸 수 없다.**

### 2.2 Unity HDRP / URP

출처: [HDRP Volumetric Lighting 17.1](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.1/manual/Volumetric-Lighting.html), [17.3 색인](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.3/manual/lighting-volumetric.html)

- **HDRP** [공식]: HDRP 에셋과 Frame Settings에서 Fog·Volumetrics를 켠다.
  광원과 불투명·반투명 오브젝트가 안개와 상호작용하는 통합 시스템이라고만 설명하고 그리드 크기는 쓰지 않는다.
  "High Quality"는 해상도를 올리며 비용이 "최대 8배".
  이전 프레임을 재사용하는 재투영은 **동적 광원과 호환되지 않아** 움직이는 광원 뒤에 잔상이 생길 수 있다고 명시한다.
- 광원별 볼류메트릭 배율·그림자 항목은 이번에 읽은 페이지에 없었다(Fog 오버라이드 페이지는 읽기에 실패).
  확인 못 한 내용은 적지 않는다.
- **URP** [제3자]: 읽은 공식 페이지에는 URP 볼류메트릭 언급이 없다.
  커뮤니티 저장소([Unity-URP-Volumetric-Light](https://github.com/CristianQiu/Unity-URP-Volumetric-Light))가 따로 존재하는 것으로 보아 기본 제공이 아니라고 추정한다 [추정].

### 2.3 Godot 4

출처: [Volumetric fog and fog volumes](https://docs.godotengine.org/en/stable/tutorials/3d/volumetric_fog.html) (원문 rst: godot-docs 저장소 `tutorials/3d/volumetric_fog.rst`)

- **방식** [공식]: 프록셀 버퍼.
  Forward+ 렌더러 전용(Mobile·Compatibility 불가).
  프로젝트 설정 `Volume Size`(XY 기준 크기), `Volume Depth`(깊이 슬라이스 수), `Use Filter`(적분 전 블러, 디테일 감소).
  `Detail Spread`로 프록셀을 카메라 가까이 몰 수 있다.
- **광원** [공식]: "모든 광원 종류"가 안개와 상호작용하고, 광원마다 `Volumetric Fog Energy`로 양을 조절한다. 0이면 계산에서 빠져 약간 빨라진다.
  광원 그림자를 켜면 안개에도 그림자가 보인다.
- **시간 재투영** [공식]: 비용은 작지만 움직이는 FogVolume·광원이 **잔상**을 남긴다.
  짧은 동적 효과는 `Volumetric Fog Energy`를 0으로 두라고 권한다.
- **안개를 "볼류메트릭 라이팅"처럼 쓰기** [공식]: 밀도를 0.0001로 낮추고 광원 `Volumetric Fog Energy`를 200~5000으로 올리면 어두운 곳은 그대로 두고 빛 닿는 곳만 밝힐 수 있다.
- **얇은 볼륨** [공식]: "얇은 FogVolume은 카메라가 움직일 때 깜박일 수 있다."
  대책은 `Volume Depth` 증가(비용) 또는 거리 `Length` 축소.
- **쿼드로 흉내 내기** [공식]: 쿼드 메시는 모든 렌더러에서 동작, 시간 재투영이 필요 없어 **"레이저처럼 빠르게 움직이는 효과"에 적합**, 볼류메트릭 안개가 효율적으로 못 그리는 작은 디테일 표현 가능, 대체로 더 쌈.
  단점은 카메라가 안개 안에 들어갈 때 감쇠가 덜 사실적, 정렬 문제, 카메라 가까이 많으면 오히려 비쌀 수 있음.

### 2.4 Bevy (bevy_pbr / bevy_light 0.18)

출처: `bevy_pbr/src/volumetric_fog/mod.rs`, `volumetric_fog.wgsl` (v0.18.0 태그), [docs.rs bevy_light](https://docs.rs/bevy_light), [volumetric fog 예제](https://bevy.org/examples/3d-rendering/volumetric-fog/)

- **방식** [공식 소스]: 후처리 단계에서 `FogVolume` 상자(AABB)와 시선의 교차 구간을 **픽셀마다 레이마치**한다.
  스텝마다 그림자맵 공간으로 옮겨 그림자를 샘플하고 HG 위상 함수를 쓴다.
  프록셀 그리드나 절반 해상도 경로는 없다.
  `step_count` 기본 64, `jitter`(TAA와 함께 쓰는 IGN 오프셋) 기본 0.
- **광원** [공식]: 카메라에 `VolumetricFog`, 볼류메트릭으로 할 광원에 **`VolumetricLight` 마커 컴포넌트**를 붙인다.
  문서 주석은 아직 "그림자맵 있는 방향광만"이라고 하지만, 셰이더에는 클러스터 점·스포트 광원 중 `VOLUMETRIC` 플래그가 있는 것을 도는 루프가 있고 공식 예제도 점·스포트에 `VolumetricLight`를 붙인다.
  즉 **문서가 코드보다 뒤처져 있다** [공식 소스 대조].
- **비용** [공식]: "비용은 방향광 수에 정비례하니 `VolumetricLight`를 아껴 쓰라"(모듈 주석).
- Plana와의 관계: Plana 광원이 Bevy식으로 Directional/Point/Spot 별도 컴포넌트이므로, "어떤 광원이 빔을 내는가"를 Bevy처럼 마커 컴포넌트로 둘지, UE·Godot처럼 광원 필드(강도 배율)로 둘지는 나중 선택지다 [추정].

### 2.5 AC4: Black Flag (Wronski, SIGGRAPH 2014)

출처: [bwronski_volumetric_fog_siggraph2014.pdf](https://www.advances.realtimerendering.com/s2014/wronski/bwronski_volumetric_fog_siggraph2014.pdf) [공식 발표]

- 프러스텀 정렬 볼륨(XY는 NDC, 깊이는 지수 분포) 160×90×64 또는 ×128, 화면 해상도와 무관한 고정 비용.
  합계 약 1.1ms(해상도 2배 시 1.6ms).
- 셀마다 라이팅 1회 → 광선 방향으로 앞에서 뒤로 누적 → 적용은 3D 텍스처 1회 조회.
  반투명 레이어 수와 무관.
- 그림자는 태양만(캐스케이드를 1024×256 ESM으로 다운샘플).
  동적 점광원은 그림자 없이 누적.
  Forward+/클러스터 컬링을 제안.
- 한계: 결과가 매우 부드럽고 "고주파 형상 디테일이 빠진다"(얇은 빔 표현 불가).
  프러스텀 정렬이라 시간 앨리어싱·깜박임.
  축소 해상도 2D 레이마치는 언더샘플링·앨리어싱·경계 문제가 있다고 비판.

### 2.6 원신 (miHoYo, Unity Dojo 2021 / Unite Seoul 2020)

출처: [「原神」におけるコンソールプラットフォーム開発](https://www.docswell.com/s/UnityJapan/KWRPQ5-210617-unity-dojo20211mihoyozhenzhongyi) [공식 발표], 요약 [nugglet 블로그](https://nugglet.github.io/posts/2022/12/console_graphics_rendering_pipeline_genshin_impact) [제3자]

- 볼류메트릭 포그: 클러스터 라이팅의 클러스터에 맞춘 카메라 프러스텀 복셀을 레이마치, 로컬 광원 포함, GPU 1ms 미만.
  로컬 광원의 투영 텍스처가 안개에 반영된다(슬라이드 45~48).
- **갓레이는 별도 패스**: 가려진 방향광으로 갓레이를 만들고, 절반 해상도 레이마치로 섀도 캐스케이드 최대 5개를 샘플한다(49~50).
  이유는 "복셀 해상도가 부족했고" 짙은 안개는 "지저분해 보여서"(51).
- 라이팅: 클러스터 디퍼드, 화면 내 광원 1024개, 실시간 그림자 광원 약 100개(36, 38).
  캐릭터와 씬은 독립적으로 렌더링 [공식 발표, 패미통 기사 경유 [제3자]](https://www.famitsu.com/news/202107/23228135.html).

### 2.7 NVIDIA Volumetric Lighting (GDC 2016)

출처: [Fast, Flexible, Physically-Based Volumetric Light Scattering – Notes](https://developer.download.nvidia.com/gameworks/events/GDC2016/Fast%20Flexible%20Physically-Based%20Volumetric%20Light%20Scattering%20-%20Notes.pdf) [공식 발표]

- 가시성이 0/1이면 산란 적분을 "빛 받는 구간"의 합으로 나눌 수 있다.
  그림자맵 깊이로 원평면을 변위시킨 광원 볼륨 메시를 그려, 앞면은 구간을 더하고 뒷면은 빼서 누적한다.
- 광원 종류별 적분: 방향광은 해석해, 점광원은 수치 적분 LUT, **감쇠 없는 스포트는 같은 LUT를 원뿔 구간으로 잘라서**, 감쇠 지수 1 스포트는 2D 조회 3번, 임의 지수는 구간 수치 적분(Newton-Cotes).
- 비용은 볼륨 개수가 아니라 **화면 덮는 픽셀 수**에 비례.
  절반 해상도가 High, 1/4 해상도 + 쌍방 업샘플이 Medium.
  포워드에서는 깊이 프리패스 필요.
- 장점: 얇은 형상을 잡고 "불연속에서 날카로운 경계", 화면 밖 차폐물의 그림자도 들어온다.

### 2.8 해석적 단일 산란 (Sun et al., SIGGRAPH 2005)

출처: [A Practical Analytic Single Scattering Model for Real Time Rendering](https://www.cs.columbia.edu/%7ebosun/sig05.htm) [공식 논문 페이지]

- 균질 매질의 등방성 점광원에 대해 단일 산란(airlight)을 닫힌 식으로 유도하고, 물리 파라미터와 무관한 작은 2D 표(F, G)로 구현한다.
  그림자는 기본 모델 밖의 "확장"으로 다룬다.

### 2.9 툰·라이브 게임 (무대 조명)

- **학원 아이돌마스터** (QualiArts, Unity 2022.3 URP 14) [공식 발표, 슬라이드 텍스트]: [발표 자료](https://speakerdeck.com/cyberagentdevelopers/xue-yuan-aidorumasutano-aidoruwoyorihui-kaseru-raiteingushou-fa).
  불투명은 디퍼드, 반투명은 Forward+, **캐릭터는 전용 포워드 경로**.
  씬 광원 약 280개, 화면 내 32개, 쿠키 32장, 픽셀당 겹침 5개 이하 권장.
  바닥 조명 등은 Unity 광원이 아닌 인스턴싱 "데칼 라이트"(약 110개).
  빔 형상 그리기 방식은 슬라이드 텍스트에 없다.
- **아이돌마스터 스탈릿 시즌** (UE4.24) [제3자, GAME Watch 기사](https://game.watch.impress.co.jp/docs/news/1414931.html): 광원 자체에는 색이 없고 머티리얼 출력에서 색을 정한다.
  광원을 많이 두려고 디퍼드 사용.
  빔 관련 내용 없음.
- **hololive 라이브** (CEDEC 2025) [제3자, Game*Spark 기사 2쪽](https://www.gamespark.jp/article/2025/08/16/156062_2.html): 핀 스포트가 겹치면 Unity 표준 광원이 하얗게 날아가서 자체 블렌딩 사용, GOBO 패턴은 텍스처 한 장을 셰이더에서 블러·회전, 얼굴 그림자는 몸과 따로 조정, 툰 다광원은 가상 법선 합산.
  볼류메트릭 빔 설명은 없다.
- 확인한 툰·라이브 공개 자료 중 **무대 빔을 어떻게 그리는지(원뿔 메시·빌보드·볼륨) 밝힌 것은 찾지 못했다.**
  업계에서 원뿔 메시 + 가장자리 페이드 셰이더를 흔히 쓴다는 인식은 있지만 이 문서에서 출처로 확인하지 못했으므로 근거로 쓰지 않는다.

## 3. 광원 처리에서 본 공통점

- **광원별 볼류메트릭 참여 조절**: UE `Volumetric Scattering Intensity`, Godot `Volumetric Fog Energy`, Bevy `VolumetricLight` 마커 — 모두 광원 단위로 켜고 끄며, 0이면 계산에서 빠진다 [공식].
- **빔 그림자는 비싼 옵션**: UE는 점·스포트 볼류메트릭 그림자가 약 3배 비용, AC4는 태양만 그림자, 원신 갓레이도 방향광만 [공식].
  모든 스포트에 그림자를 주는 엔진은 없었다.
- **시간 재투영의 잔상은 모두 겪는다**: UE·HDRP·Godot 문서가 빠르게 변하는 광원 뒤 잔상을 공통 제약으로 적고, 대책은 "그 광원을 안개에서 빼라"다 [공식].
  Plana R2(PR #104)의 광원 변화 시 이력 버리기는 이 문제를 엔진 차원에서 직접 푼 것이라 이들보다 한 걸음 더 나간 편이다 [추정].
- **얇은 빔 ≠ 프록셀**: AC4, 원신, Godot이 모두 프록셀 해상도로는 얇은 빔을 못 그린다고 말한다 [공식].

## 4. Plana M8 빔 방식 선택에 주는 시사점

Plana 후보: `Raymarch`, `RaymarchHalf`, `Mesh`, `Analytic` (측정: 프로젝트 파일 `reviews/M8_Beam_Compare.md`).

| 후보 | 외부 근거 | 시사점 |
| --- | --- | --- |
| Raymarch (풀 해상도) | Bevy 방식과 같음. Bevy도 "비용이 광원 수에 비례, 아껴 쓰라" [공식] | 무대 빔 16~32개에는 맞지 않음(Plana 실측 1.8~3.8ms와 일치) |
| RaymarchHalf | 원신 갓레이(태양 1개), NVIDIA High 설정 [공식]. AC4는 축소 해상도 2D 레이마치의 언더샘플링·경계 문제 지적 [공식] | 광원이 **하나**일 때 쓰인 사례. 많은 스포트 + 깊이 업샘플 무늬는 외부 자료도 경고하는 약점 |
| Mesh (원뿔 메시) | Godot이 레이저 같은 빠르고 작은 효과에 쿼드 권장 [공식]. NVIDIA는 그림자맵 변형 메시 + 해석적 적분 [공식] | 메시 자체는 유효한 업계 방식. Plana 구현(4탭 그림자 메시)의 노이즈는 방식의 한계라기보다 구현 문제일 수 있음 [추정] |
| Analytic | Sun 2005 닫힌 식, NVIDIA의 "스포트는 원뿔 구간으로 자른 해석적 적분" [공식] | **외부 근거가 가장 탄탄**. 그림자는 기본 모델 밖이라 별도 처리 필요 |

**권고(참고)**: 이미 고른 "해석적 + 그림자 확인 탭(그림자 아틀라스 있는 스포트만)"(PR #106)은 외부 사례와 잘 맞는다.
근거는 ① 넓은 헤이즈는 프록셀, 얇은 빔은 별도 경로라는 업계 공통 구조, ② 스포트에 해석적 적분을 쓰는 NVIDIA 방식, ③ 그림자를 일부 광원에만 주는 UE·AC4·원신의 관행이다.
나중에 퍼포머 그림자 경계가 흐리거나 8탭 노이즈가 문제 되면, NVIDIA처럼 **그림자맵 깊이로 구간을 잘라 해석적으로 적분**하는 방향이 다음 단계 후보다(탭 수를 늘리는 것보다 경계가 또렷함).
광원 API 쪽은 UE·Godot처럼 광원별 빔 강도 배율(0 = 제외)을 두는 것이 공통 관행이다.

## 5. 확인하지 못한 것

- Unity HDRP Fog 오버라이드·광원별 볼류메트릭 항목(페이지 읽기 실패), URP 공식 입장
- Frostbite(Hillaire 2015) 슬라이드 본문(초록만 읽음), Doom Eternal 발표에는 볼류메트릭 내용 없음, CoD 볼류메트릭 발표는 이번에 읽지 않음
- 툰·라이브 게임의 무대 빔 형상 방식(공개 자료에서 찾지 못함)
