# 툰 렌더링 공개 기법 정리 (MooaToon 대체 출처)

기준: PlanaEngine `main` da21f89 · 관련 문서: [MOOATOON_COMPARISON.md](MOOATOON_COMPARISON.md)

## 0. 목적과 원칙

[MOOATOON_COMPARISON.md](MOOATOON_COMPARISON.md)의 라이선스 절에서 정리했듯 MooaToon은 코드·에셋뿐 아니라 저자가 설계한 "Rendering Technology"까지 상업 라이선스 대상이라고 주장한다.
그래서 Plana의 툰 기능은 **MooaToon 이전부터 공개된 발표·논문·문서를 출처로 삼아 독자 구현**해야 한다.
이 문서는 그 출처 목록이고, 4절에서 MooaToon 문서의 P1 항목 세 가지를 공개 출처에 하나씩 연결한다.

원칙:
- 구현 근거는 이 문서의 출처와 일반 수학만 쓴다.
  MooaToon 문서의 `[코드]` 항목은 "같은 문제를 MooaToon도 겪었다"는 확인용으로만 본다.
- **커뮤니티 리버스 엔지니어링 셰이더는 출처로 쓰지 않는다.**
  원신·스타레일을 흉내 낸 공개 저장소(예: StarRailNPRShader, HoyoToon)는 게임 에셋과 셰이더를 분석해 만든 것이라 권리 관계가 불분명하다.
  개념 확인용 검색 결과로만 보고 코드를 읽어 옮기지 않는다.
- 상용 툴 문서(Unity Toon Shader, Anime Shading Plus)는 **기능 설명**만 참고한다.
  UTS 소스는 Unity Companion License(Unity 의존 프로젝트 전용)라 Plana에 코드를 옮길 수 없다.

확인 수준 표시: **[본문]** 은 원문(슬라이드 텍스트, 논문, 매뉴얼 페이지)을 직접 읽고 확인한 내용, **[초록]** 은 세션 소개 페이지만 읽은 것, **[서지]** 는 제목·저자·연도만 확인한 것이다.

## 1. 핵심 출처

### 1.1 Guilty Gear Xrd (Arc System Works, GDC 2015) [본문]
- Junya C. Motomura, "GuiltyGearXrd's Art Style: The X Factor Between 2D and 3D", GDC 2015.
  슬라이드: <https://www.ggxrd.com/Motomura_Junya_GuiltyGearXrd.pdf> · GDC Vault: <https://gdcvault.com/play/1022031/GuiltyGearXrd-s-Art-Style-The>
- 슬라이드에서 확인한 내용(슬라이드 텍스트 기준 번호):
  - **명암 판정 = step 함수**(17~18): 입력은 임계값, 광원 벡터, 법선.
    "90도는 여기서의 임계값일 뿐 다른 값이어도 된다".
  - **정점색 한 채널을 임계값 오프셋으로 사용**(18): "We used a channel from the Vertex Colors as an offset on the Threshold."
    빛에서 가려진 곳일수록 덜 밝혀지게(차폐), 0이면 항상 그림자.
    일부는 텍스처로도 같은 일을 하지만 해상도 독립적인 정점색을 선호(15, 18).
  - **캐릭터마다 전용 광원 벡터**(19): 전역 라이팅을 쓰지 않는다.
    대전 중엔 고정, 컷신에선 캐릭터와 함께 매 프레임 애니메이션.
  - **그림자 색 = 베이스 × 틴트 텍스처**(22): 피부 그림자의 붉은 기처럼 "빛이 재질을 통과한 느낌"을 틴트로 표현.
  - **외곽선 = 법선 방향으로 확장한 역 헐**(23), 정점색으로 폭 조절·지우기.
    **내부선 = 축 정렬 선 텍스처 + 특수 UV**(24).
  - **법선 수작업 편집**(15, 20): 특히 얼굴.
- 슬라이드에는 ILM 텍스처의 채널별 의미(스페큘러, 그림자 오프셋 등)가 명시되어 있지 않다.
  채널 배치는 이후 일본 기술 기사(4Gamer 西川善司 연재 등)에서 널리 알려졌지만, Plana 문서는 슬라이드에 있는 "임계값 오프셋 채널" 개념만 근거로 삼는다.

### 1.2 Team Fortress 2 (Valve, SIGGRAPH/NPAR 2007) [본문]
- Jason L. Mitchell, Moby Francke, Dhabih Eng, "Illustrative Rendering in Team Fortress 2", SIGGRAPH 2007 Advanced Real-Time Rendering 코스 노트 3장 / NPAR 2007. <https://www.advances.realtimerendering.com/s2007/Mitchell-IllustrativeRenderingInTF2(Siggraph07%20Course%20Notes).pdf> · <https://www.cs.princeton.edu/courses/archive/fall07/cos597B/papers/mitchell-team-fortress.pdf>
- 확산광 식(식 1): `k_d * [ a(n) + Σ_i c_i * w( (α(n·l_i) + β)^γ ) ]`, TF2는 α=β=0.5, γ=1(Half Lambert).
  - **워프 함수 w()는 광원마다 각각 Half Lambert 값에 적용**된다("applied to the scalar Half Lambert term for each of the diffuse light sources").
    그 뒤 광원 색 c_i를 곱해 합산한다.
  - w()는 아티스트가 그린 **1D 텍스처 룩업**이고 결과는 RGB(어두운 쪽 차가운 색, 경계의 붉은 띠)다.
    Lake et al. 2000을 텍스처 간접 참조의 선행 연구로 인용한다.
  - 앰비언트 a(n)은 6방향 앰비언트 큐브, 합 밖에 있다.
- 림(식 2): 광원별 `max(스페큘러, f_r·k_r·(v·r_i)^k_rim)` + 전용 림 `(n·u)·f_r·k_r·a(v)`(위쪽 법선에만, 앰비언트 큐브 색).
  `k_r`은 아트가 그린 **림 마스크 텍스처**.
- 식에 그림자·감쇠 항은 없다(논문이 다루지 않음).

### 1.3 Lake et al. 2000 [서지]
- Adam Lake, Carl Marshall, Mark Harris, Marc Blackstein, "Stylized Rendering Techniques for Scalable Real-Time 3D Animation", NPAR 2000. 1D 텍스처로 n·l을 양자화하는 하드웨어 셀 셰이딩의 고전 출처.
  TF2가 인용한다.

### 1.4 Honkai Impact 3rd (miHoYo, Unite Tokyo 2018) [본문, 일부 슬라이드는 이미지]
- Jack He, 「『崩壊3rd』開発者が語るアニメ風レンダリングの極意」, Unite Tokyo 2018. <https://docswell.com/s/UnityJapan/KWLQP5-unite-tokyo-20183rd>
- 다루는 것: Multi-Channel 2D Ramp(Diffuse/Specular 분리, 슬라이드 22~23), Main Light + IBL + Rim, PCSS 소프트 섀도와 **뷰 의존 캐릭터 전용 섀도 맵**, 정점색 마스크로 얼굴 음영 보정, 탄젠트 기반 다층 이방성 헤어(지터 맵), 외곽선 3종(기하 역 헐 + 원근 보정 폭, 크리스 엣지 전처리, 이미지 공간 깊이/법선 검출, 40~42), HBAO 기반 애니 스타일 AO, 블렌드셰이프 표정.

### 1.5 원신·붕괴: 스타레일 공식 발표 [초록/서지]
- "'Genshin Impact': Crafting an Anime Style Open World", GDC 2021. <https://gdcvault.com/play/1027538/-Genshin-Impact-Crafting-an> — 초록은 아트 방향·파이프라인·게임 디자인 위주이고 렌더링 수식은 없다.
- Zhenzhong Yi, 「『原神』におけるコンソールプラットフォーム開発」, Unity Dojo 2021. <https://www.docswell.com/s/UnityJapan/KWRPQ5-210617-unity-dojo20211mihoyozhenzhongyi> — 콘솔 이식·렌더링 파이프라인 발표 [서지].
- **붕괴: 스타레일은 공식 렌더링 기술 발표를 찾지 못했다**(GDC 2025 관련 결과는 인터뷰).
  스타레일 계열 기법을 인용할 때는 아래 SDF 얼굴 그림자처럼 업계 일반 기법으로 확인되는 것만 쓴다.

### 1.6 Hi-Fi RUSH (Tango Gameworks, GDC 2024) [초록]
- Kosuke Tanaka, Takashi Komada, "3D Toon Rendering in 'Hi-Fi RUSH'", GDC 2024. <https://gdcvault.com/play/1034330/3D-Toon-Rendering-in-Hi>
- 초록: 커스텀 UE4 디퍼드 툰 렌더러, comic shader, **toon lights**, 동적/정적 섀도 맵 전략, 라이트 프로브 GI, **얼굴 그림자 구현**.
  슬라이드를 확보하면 로컬 라이트 처리의 가장 직접적인 공개 출처가 될 수 있다(후속 과제).

### 1.7 Unity Toon Shader (UTS) 매뉴얼 [본문]
- <https://docs.unity3d.com/Packages/com.unity.toonshader@0.12/manual/index.html>, 라이선스: Unity Companion License(저장소 `LICENSE.md`).
- 참고할 기능 설명:
  - **Shading Step & Feather**(`ShadingStepAndFeather.html`): Base/1st/2nd 셰이드 경계와 페더.
    "Point Light Settings"의 **Step Offset**은 "ForwardAdd 패스에서 추가되는 실시간 포인트 라이트의 경계를 미세 조정"한다.
    즉 로컬 라이트도 계단 경계를 가진다(같은 값을 쓰는지는 매뉴얼에 없음).
    "System Shadow Level"로 수신 그림자가 툰 경계와 섞이는 정도를 조절.
  - **Shadow Control Maps**(`Basic.html`): 1st/2nd Shading Position Map으로 UV 공간에 고정 그림자 위치를 지정.
  - **Rim Light**(`Rimlight.html`): Light Direction 림(광원 방향 쪽만), Inverted Light Direction 림, **Rim Light Mask** 텍스처.
  - **Outline**(`Outline.html`): Normal Direction / Position Scaling 모드, Outline Width Map, **Nearest/Farthest Distance**로 거리별 폭, Baked Normal Map.

### 1.8 SDF(임계값) 얼굴 그림자 [본문]
- 개념: 광원이 얼굴 정면에서 0~180° 돌아갈 때 각 각도의 그림자 마스크를 여러 장 그리고, 이를 거리장 보간으로 **임계값 맵 한 장**으로 합친다.
  셰이더는 광원과 얼굴 정면의 각도(0~1)를 이 맵 값과 비교하고, 광원이 좌/우 어느 쪽이냐에 따라 UV를 뒤집거나 채널을 바꾼다.
- Anime Shading Plus 문서: 0~180°를 9개 각도로 나눠 한쪽 얼굴 마스크를 그리고(2장 이상이면 됨) 도구로 병합, 얼굴 정면은 헤드 본 Transform에서 가져온다. <https://erichu33.github.io/ASPDocs/en/articles/face-shadow-map-creation-and-baking-workflow.html>
- Tian, "Stylized Character Rendering"(2021): 광원과 얼굴 시작 방향의 각도를 0~1로 바꾸고, 광원이 얼굴 정면과 평행해지는 지점에서 R/G 채널을 전환하는 방식.
  원신이 먼저 쓴 방식으로 알려졌다고 언급. <https://tianc377.github.io/posts/StylizedCharacterRendering>
- 병합 알고리즘의 근거는 일반 거리 변환이다: Jump Flooding(Rong & Tan, I3D 2006, <https://www.comp.nus.edu.sg/~tants/jfa/i3d06.pdf>) 또는 8SSEDT 같은 EDT로 각 마스크의 부호 거리장을 만들고, 인접 각도 사이에서 거리장이 0이 되는 지점을 선형 보간해 임계값을 얻는다.
  MooaToon이 쓰는 `sdf_shadow_threshold_map` 도구 없이 쿠커에서 직접 구현 가능하다.
- Plana는 이미 헤드 본 기반 정면/우측 벡터를 쓰므로(정점 베이크 불필요) 이 출처들과 같은 구조다.

### 1.9 앞머리(헤어) 그림자 [본문]
- Anime Shading Plus "Depth Offset Shadow Pass": **지정 레이어/렌더링 레이어 마스크에 속한 머리카락만** 깊이를 별도 RT에 그리고, 오프셋한 위치에서 이 깊이를 샘플한다.
  같은 머티리얼은 머티리얼 ID로 자기 그림자에서 제외. <https://erichu33.github.io/ASPDocs/en/articles/about-asp-s-render-passes.html>
- Tian(2021): 게임 중엔 텍스처에 그린 고정 그림자, 컷신 클로즈업에선 커스텀 스텐실 기반 포스트 프로세스로 동적 앞머리 그림자.
- 공통점: **"가리는 쪽이 머리카락"이라는 판정은 깊이만이 아니라 별도 식별(레이어 마스크로 만든 전용 깊이 RT, 또는 스텐실)로 한다.**

### 1.10 외곽선 [본문/서지]
- 역 헐: GGXrd(1.1), Honkai 3rd(1.4), UTS(1.7) 모두 정점색 폭 + 법선 확장.
  하드 엣지 대응 스무딩 법선 베이크는 UTS의 Baked Normal Map과 같은 개념.
- 이미지 공간: Honkai 3rd(깊이/법선 검출, 일정 비용), Ben Golus, "The Quest for Very Wide Outlines"(Jump Flood 기반 넓은 외곽선) <https://bgolus.medium.com/the-quest-for-very-wide-outlines-ba82ed442cd9> [서지].
- 거리별 폭: UTS의 Nearest/Farthest Distance, Honkai 3rd의 원근 보정 폭.

### 1.11 헤어 하이라이트 [서지]
- Kajiya & Kay, "Rendering Fur with Three Dimensional Textures", SIGGRAPH 1989.
- Thorsten Scheuermann, "Practical Real-Time Hair Rendering and Shading", SIGGRAPH 2004 Sketch(ATI).
  탄젠트 시프트 텍스처로 두 개의 하이라이트 로브를 밀어내는 방식. <https://history.siggraph.org/wp-content/uploads/2022/12/2004-Talks-Scheuermann_Practical-Real-Time-Hair-Rendering-and-Shading.pdf>
- Honkai 3rd(1.4): 탄젠트 기반 다층 스페큘러 + 플로우/지터 맵.

### 1.12 명조 Wuthering Waves (Kuro Games, Unreal Fest Tokyo/Shanghai 2025) [기사 요약]
- 王鑫, 「『鳴潮』のレイトレーシング」, Unreal Fest 2025.
  요약 기사: <https://gamemakers.jp/article/2026_01_26_129127/>
- 캐릭터 간접광: 머리·얼굴은 구면 법선, 몸 전체 법선은 카메라 쪽으로 당겨 저주파로 만들고, 결과를 HSV로 바꿔 채도·명도를 자르며 피부는 주변 색이 덜 묻게 따로 보정.
  Plana `ToonShading.slang` 8단계(`Indirect*` 튜닝 값)가 이 방식을 따른다.
- 캐릭터는 씬 물체의 그림자만 받고 자기 몸 그림자는 받지 않는다(인스턴스 마스크).
  Plana는 아직 4-CSM 셀프 섀도를 그대로 받는다.
- 개발사 인터뷰(Unreal Engine, 2024): 공연용 특수 얼굴 그림자 텍스처(정수리 광원 등), 시간대별 캐릭터 밝기 커브. <https://www.unrealengine.com/developer-interviews/exploring-the-post-apocalyptic-charm-of-asg-open-worlds-in-wuthering-waves>

## 2. MOOATOON_COMPARISON의 기법별 공개 출처 매핑

| MooaToon 기법 | 공개 출처 | 비고 |
| --- | --- | --- |
| Diffuse Ramp(1D 텍스처, Half Lambert 축) | TF2 식 1(1.2), Lake 2000(1.3), Honkai 3rd Multi-Ramp(1.4) | RGB 램프 자체는 TF2가 명시. Plana의 "A = lit 블렌드" 규약은 GGXrd의 베이스/틴트 2색(1.1)과 램프를 결합한 독자 규약으로 설명 가능 |
| Ramp 오프셋 / AO로 경계 제어 | GGXrd 정점색 임계값 오프셋(1.1), UTS Position Map(1.7) | 4.3 참조 |
| Specular Ramp | Honkai 3rd Diffuse/Specular 분리 Ramp(1.4) | |
| 얼굴 SDF | 1.8 | |
| 앞머리 그림자 | 1.9 | |
| 광원 방향 화면 공간 림 | UTS Light Direction 림(1.7), TF2 광원별 림 + 림 마스크(1.2) | 화면 공간 깊이 오프셋 자체는 Plana가 이미 보유 |
| 외곽선(스무딩 법선, 정점색 폭, 거리 커브) | 1.10 | |
| Kajiya-Kay 헤어 | 1.11 | |
| 캐릭터 전용 광원/노출 | GGXrd 캐릭터 전용 광원 벡터(1.1) | 노출 배율은 일반 톤매핑 설계 |
| 캐릭터 전용 섀도 맵, 셀프 섀도 제어 | Honkai 3rd 뷰 의존 캐릭터 섀도 맵(1.4), Hi-Fi RUSH 섀도 맵 전략(1.6, 초록) | |

## 3. Plana 현재 상태 (요약)

`engine/render/shaders/ToonShading.slang`, `LocalLighting.slang` 기준.
- 키 광원: `RampU = saturate(NdotL*0.5 + 0.5 + CustomParams.x*0.5)` → 얼굴은 SDF로 대체 → `RampU *= Shadow * (1 - HairShadow)` → 램프 샘플.
- 앞머리 그림자: 얼굴 픽셀에서 오프셋한 화면 위치의 장면 깊이(`SampleToonSceneViewDepth`)만 비교한다.
  가린 것이 머리카락인지는 보지 않는다.
- 로컬 라이트(`EvaluateLocalLightsToon`): 램프를 쓰지 않고 `smoothstep(0.45, 0.65, HalfLambert)` 고정 밴드 + 0.15 wrap + 역광 림.

## 4. P1 항목 → 공개 출처와 구현 방향

### 4.1 로컬 라이트도 같은 Ramp로 평가 + 광원별 그림자 색 기여
- **출처**: TF2 식 1이 "광원마다 Half Lambert에 같은 1D 워프를 적용하고 광원 색을 곱해 합산"을 명시한다(1.2).
  UTS도 ForwardAdd 포인트 라이트에 계단 경계와 별도 Step Offset을 둔다(1.7).
  툰 라이트를 별도 개념으로 다루는 예로 Hi-Fi RUSH(1.6, 초록).
- **광원별 그림자 색 기여**: TF2 식을 그대로 쓰면 광원마다 어두운 쪽 색(램프 왼쪽)이 더해져, 광원이 많을수록 뒷면이 밝아진다.
  GGXrd는 캐릭터당 전용 광원 하나로 그림자 형태를 정한다(1.1).
  둘을 합치면 "**그림자 색(램프 A가 0인 쪽의 Shadow Color 항)은 키 광원만 기여하고, 로컬 라이트는 밝은 쪽(lit) 성분만 램프 경계를 따라 더한다**"가 되고, 이를 광원별 계수 `ShadeContribution`(키 1, 로컬 기본 0)으로 일반화한다.
  이 계수는 위 두 공개 출처에서 바로 유도되는 Plana 설계다.
- **구현 스케치**: 로컬 라이트 루프에서 `U = HalfLambert(N, L_i)`(+ 4.3의 오프셋, `min`으로 광원 그림자 결합) → 캐릭터 파츠의 램프 행 샘플 → `lerp(ShadowColor * ShadeContribution_i, BaseColor, Ramp.a) * Ramp.rgb * Radiance_i`.
  포워드 클러스터 루프라 광원당 텍스처 샘플 1회 증가.
  역광 림 항은 1.7/1.2의 광원 방향 림으로 따로 유지.
- **검증**: M7 무대 장면 골든 이미지에서 색 광원 경계가 키 광원과 같은 계단으로 떨어지는지, 광원 8개 이상에서 뒷면 노출이 키 광원만 있을 때와 같은지.

### 4.2 앞머리 그림자에 "가린 픽셀이 머리카락인지" 판정
- **출처**: Anime Shading Plus의 헤어 전용 깊이 패스(레이어 마스크로 머리카락만 그린 깊이 RT를 오프셋 샘플, 1.9), Tian의 스텐실 기반 동적 앞머리 그림자(1.9).
  화면 공간에서 광원 방향으로 오프셋해 깊이를 비교하는 것 자체는 일반적인 화면 공간 그림자(접촉 그림자) 기법이다.
- **구현 방향(둘 중 택1)**:
  1. 기존 프리패스 스텐실의 "가장 앞 불투명 표면이 머리카락" 비트를 스텐실 뷰로 바인드리스 노출하고, 오프셋 위치에서 깊이 비교와 함께 확인한다.
     추가 패스가 없다.
  2. ASP처럼 머리카락만 그린 깊이 RT를 따로 만든다(R16/R32F, 캐릭터 바운딩 영역만).
     머리카락이 손·소품 뒤에 있을 때도 그림자가 맞게 나오지만 패스가 하나 는다.
  - 1부터 시작하고, 손이 앞머리 앞을 가리는 샷에서 그림자가 끊기는 문제가 보이면 2로 간다.
- **검증**: 손·마이크·모자가 얼굴 앞을 지나는 테스트 샷에서 가짜 앞머리 그림자가 사라지는지.

### 4.3 픽셀 단위 그림자 마스크(오프셋/AO 채널) + `min` 결합
- **출처**: GGXrd 슬라이드 18의 "정점색 채널을 임계값 오프셋으로 사용, 차폐 영역은 덜 밝혀지고 0이면 항상 그림자", 슬라이드 15의 "일부는 텍스처로"(1.1).
  UTS의 Shading Position Map(1.7)과 Honkai 3rd의 정점색 마스크 얼굴 보정(1.4)도 같은 계열이다.
- **구현 방향**: 머티리얼에 마스크 텍스처 1장 + 채널 선택(`.cook.json`), 정점색 채널도 선택 가능하게 한다(GGXrd가 정점색을 선호한 이유: 해상도 독립).
  `U = min(HalfLambert + Offset(mask), AO(mask), ShadowU)`.
- **선형 값의 cos 공간 변환**: 이는 일반 수학이다.
  램프 축 U = 0.5·cos θ + 0.5는 각도에 대해 비선형인데, 그림자·AO·앞머리 그림자 값 v ∈ [0,1]은 선형 가시도다. v를 각도 축에서 선형인 값(θ = (1 - v)·π)으로 보고 `U_v = 0.5·cos((1 - v)·π) + 0.5`로 같은 cos 공간에 옮긴 뒤 `min`을 취해야, 그림자 가장자리와 램프 경계가 같은 계단에 맞물린다.
  현재의 곱(`RampU *= Shadow`)은 PCF 반그림자에서 밝은 면을 그림자 쪽으로 끌어당긴다.
  출처가 필요 없는 수식이므로 Plana 문서에 유도를 남기고 구현한다.
- **검증**: 골든 이미지가 바뀌므로 별도 PR.
  반그림자 경계에서 램프 계단이 두 번 나오지 않는지 확인.

## 5. 후속 조사 후보
- Hi-Fi RUSH GDC 2024 슬라이드(툰 라이트, 얼굴 그림자): 공개되면 4.1의 가장 직접적인 출처.
- Arc System Works의 후속 발표(Dragon Ball FighterZ, Granblue Fantasy Versus 계열 GDC/CEDEC)와 Cygames 우마무스메 CEDEC 발표에서 로컬 라이트·셀프 섀도 처리 확인.
- 4Gamer·CGWORLD의 GGXrd 기술 기사에서 ILM 채널 배치를 원문으로 확인(현재 슬라이드에는 없음).
