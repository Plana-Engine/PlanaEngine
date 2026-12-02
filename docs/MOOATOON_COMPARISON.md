# MooaToon 셰이더 분석 및 Plana Toon 비교

작성일: 2026-12-02 · 기준: PlanaEngine `main` 40051bc, MooaToon 5.6/5.7 공식 문서

## 0. 출처와 범위

- **MooaToon**은 Jason Ma가 만든 UE5 툰 렌더링 솔루션으로, 수정된 UE 엔진 포크(`MooaToon-Engine`, 셰이더 핵심은 `ToonShadingCommon.ush` 등)와 플러그인(머티리얼·Ramp 아틀라스·LookDev 블루프린트), Houdini 베이킹 파이프라인으로 구성된다.
- 엔진 포크 저장소는 UE EULA 때문에 **Epic 계정과 연동된 GitHub 계정만 접근 가능**하다. 이 분석은 공개된 공식 문서 저장소(`Jason-Ma-0012/jason-ma-0012.github.io`, mooatoon.com 원본)와 설치 도구 저장소를 근거로 한다. 셰이더 소스를 직접 읽지 않았으므로, 문서에 명시되지 않은 내부 구현(GBuffer 비트 배치 등)은 문서의 제약 사항에서 **추론**한 것이며 본문에 "(추론)"으로 표시했다.
- **라이선스**: MooaToon 라이선스는 엔진 변경분·플러그인 콘텐츠뿐 아니라 저자가 설계한 "Rendering Technology(기술 개념)"까지 상업적 사용 시 상업 라이선스를 요구한다고 명시한다. 따라서 Plana는 MooaToon 코드·에셋(Ramp 아틀라스, 커브, 머티리얼)을 가져오지 않고, 아래 제안도 **MooaToon 이전부터 공개된 업계 기법**(Guilty Gear Xrd GDC 2015/4Gamer 기사, UTS, 원신 계열 SDF 얼굴 그림자, Kajiya-Kay 등)을 출처로 삼아 독자 구현해야 한다. 이 문서는 요약·비교만 하며 코드를 옮기지 않았다.

## 1. MooaToon 아키텍처: UE 디퍼드 파이프라인에 끼워 넣는 방식

| 항목 | 내용 |
| --- | --- |
| 셰이딩 모델 | UE에 Toon 전용 Shading Model을 추가. Base Pass에서 머티리얼 입력을 GBuffer에 쓰고, 디퍼드 라이팅 패스가 **광원마다** Toon BxDF(Ramp 샘플)를 평가한다. 그래서 디렉셔널·포인트·스팟·렉트 라이트가 모두 같은 Ramp 규칙으로 누적된다. |
| GBuffer | 기존 CustomData 슬롯만으로는 부족해 **GBuffer RT를 1장 추가**한다. 이 때문에 Base Pass Velocity 쓰기 또는 Water의 Velocity 강제 출력과 겹치면 동시 바인딩 RT가 8장을 넘어 크래시가 난다(공식 문서에 Velocity Pass 설정 금지 사항과 `r.Water.SingleLayer.ForceVelocity=0` 기본값 변경으로 명시). |
| 비트 예산 | ID Map 값 간 최소 차이 8/255, Ramp UV Offset 최대 범위 CVar(`r.Mooa.DiffuseColorRamp.UVOffsetMaxRange`)가 "GBuffer 비트 깊이 제약"으로 존재한다 → 파츠 ID는 약 5비트, Ramp 오프셋은 저정밀 정규화 값으로 패킹된 것으로 보인다(추론). |
| 파라미터 배치 | 5.4에서 "픽셀 단위 제어가 필요 없는 값"을 머티리얼에서 빼서 **Post Process Volume 파라미터와 `r.Mooa.*` CVar**로 옮겼다(GBuffer 대역폭 절약). 머티리얼에는 Ramp 인덱스, 오프셋, AO, 마스크 같은 픽셀 단위 값만 남는다. |
| Ramp 데이터 | Diffuse/Specular 각각 **전역 Ramp 아틀라스(Curve Atlas)** 를 Project Settings에 하나씩 지정. 커브 하나가 아틀라스의 한 행이고, 머티리얼은 행 인덱스만 GBuffer에 쓴다 → 디퍼드에서도 머티리얼별 Ramp를 쓸 수 있다. |
| 그림자 | 셀프 섀도 제어는 **하드웨어 레이 트레이싱 섀도** 필수. RT 섀도의 Any-hit/Hit 셰이더에서 맞은 머티리얼의 ID를 읽어 "자기 그림자 끄기", "다른 ID로 그림자 안 드리우기"를 판정한다. RT가 없으면 광원 공간 깊이 바이어스(`Shadow Bias`, cm 단위)로 대체. |
| GI | Lumen 전제. Toon 머티리얼의 간접광에 `GI Directionality`(Lumen 방향성 ↔ SH 평균), `GI Color/Intensity` 덮어쓰기를 적용. |
| 외곽선 | 오버레이 머티리얼 슬롯을 본뜬 전용 `Mooa Outline Material` 슬롯(5.5): 같은 메시를 **불투명 + 역 컬링**으로 한 번 더 그린다(이전엔 반투명 오버레이라 비쌌음). |
| 지원 범위 | 모바일·Substrate 미지원. 셀프 섀도 기능은 RT 필수. |

## 2. MooaToon 기법별 정리

### 2.1 Diffuse: 전역 Ramp 라이팅
- 가로축은 NoL(0 역광, 1 정면광). Ramp 텍셀 **RGB = 확산광 색, A = Base Color ↔ Shadow Color 블렌드 계수**.
- 평가 순서(공식 의사코드 요약): `U = min(NoL + 오프셋, AO, 그림자)` → 아틀라스 샘플 → `lerp(ShadowColor, BaseColor, Ramp.a) * Ramp.rgb * LightColor`.
- 결과적으로 이진화, 3단, 피부용, 노이즈 오프셋 등 모든 명암 전이가 **커브 데이터만으로** 표현되고 셰이더 분기가 없다.
- `AO`는 경계 위치를 바꾸지 않고 그림자를 "더하는" 용도, `Diffuse Ramp Offset`은 경계 위치 자체를 미는 용도로 구분한다(Guilty Gear의 정점색/ILM G 채널과 같은 역할).
- 옵션: `EnablePostRampShadow`(구름 그림자처럼 넓고 옅은 그림자는 Ramp 뒤에 곱해 캐릭터와 배경을 일치시킴), `EnablePostRampMaterialAO`.
- **Shadow Color Intensity(광원 타입별)**: Ramp 라이팅은 뒷면도 Shadow Color로 밝히므로 광원이 많으면 캐릭터가 과다 노출된다. 그래서 광원 타입별로 Shadow Color 기여를 끄고 켠다(기본: 디렉셔널만 1).

### 2.2 Specular: Specular Ramp
- 가로축은 "경험적으로 정규화한 PBR 스페큘러 세기"(0 하이라이트 가장자리, 0.5 PBR 이진화 범위, 1 중심). 이진화·소프트·3단·색 테두리를 Ramp 데이터로 고른다.
- 5.6에서 UV 분포와 세기를 다시 조정해 Bloom이 PBR 스페큘러와 비슷하게 반응하도록 극값을 억제했다.

### 2.3 그림자 형태
- 법선 수정(Houdini 노멀 트랜스퍼: 단순 프록시 메시의 법선을 가장 가까운 정점에서 복사), 마스크 맵(AO/Ramp 오프셋 채널)으로 형태 제어. 마스크는 `Global Mask Map` 한 장의 채널을 골라 써서 텍스처 샘플 수를 줄인다.
- **Distance Field 얼굴 그림자**: 정점마다 얼굴 정면 방향을 UV2/3에 베이크(UE 스크립트 액션 또는 Houdini). 여러 각도의 그림자 마스크를 `sdf_shadow_threshold_map`(오픈소스)로 SDF 임계값 맵 1장(R16F, 밉 없음)으로 합친다. **멀티 라이트 지원**.
- 모프 타깃이 얼굴 법선을 망가뜨리지 않도록 메시 임포트 옵션 `Mooa Morph Targets Normal Intensity = 0`을 제공.

### 2.4 앞머리 그림자 (Screen Space Depth Test Hair Shadow)
- 얼굴 픽셀에서 화면상 광원 방향으로 일정 폭만큼 이동해 깊이를 샘플하고, **그 픽셀이 머리카락 ID이면서** 더 가까우면 가려진 것으로 본다. 얼굴/머리 ID는 머티리얼 플래그(`Is Face`/`Is Hair`) 또는 ID Map에서 온다.
- RT 헤어 섀도는 비용 대비 낫지 않아 5.4에서 제거했다.

### 2.5 스크린 스페이스 림라이트
- 법선 방향으로 화면 공간 오프셋 후 깊이 차이를 보는 방식이라 곡률과 무관하게 폭이 일정하다. 머티리얼 파라미터 + 텍스처/정점색으로 **국소 폭** 제어, 전역 CVar(`MaxWidth`, `MaxDepthTestDistance`, `MaxDepthFadeDistance`). 반투명 림은 Lumen Front Layer Translucency의 깊이를 이용.

### 2.6 외곽선
- Inverted Hull. 하드 엣지에서 끊기지 않도록 **스무딩 법선을 UV3/4에 베이크**(UE 스크립트 또는 Houdini, 곡률도 함께).
- 정점색 A로 폭(필압 흉내). 5.3 문서 기준 **폭은 커브 에셋으로 제어**: X축 = 현재 픽셀의 월드 크기(거리·FOV·해상도를 한 번에 반영), Y축 = 폭. 모프 타깃이 외곽선에 반영되려면 Skin Cache를 Inclusive로.
- 내부선(텍스처, Homura 스타일 UV)은 아트 작업으로 해결. SDF 내부선, 포스트 프로세스 외곽선은 미지원(마켓 플러그인 권장).

### 2.7 헤어 하이라이트
- **탄젠트 트랜스퍼 기반 Stylized Kajiya-Kay**: 타원체의 탄젠트를 머리카락에 전사(Houdini)해 토폴로지와 무관한 링 모양을 만들고, Specular Mask와 Specular Ramp Offset 맵(노이즈 또는 마스크 절반 밝기)으로 모서리를 다듬는다. Specular Ramp로 색·경계 전이.

### 2.8 간접광과 라이팅 워크플로
- `GI Directionality` 1 = Lumen 그대로(입체감 최대), 0 = SH의 전방향 평균(균일, 실내에선 Skylight가 없어 검게 됨).
- **Lighting Channel과 그림자 분리**: `Mooa Cast Shadows to Lighting Channels`로 조명은 캐릭터/배경을 나누면서 그림자는 공유.
- 룩뎁 규약: 광원 세기 π, 흰색, `Tone Curve Amount` 0(텍스처 색 보존), 기본 이진 Ramp부터 시작. "Shadow Color 우선(영상)" 대 "GI 우선(오픈월드)" 중 하나를 프로젝트 초기에 확정.

### 2.9 포스트 프로세싱
- MooaToon 자체의 별도 포스트 체인은 거의 없고 **UE PPV를 확장해 Toon 전역 파라미터 패널로 사용**한다(Shadow Bias, GI, Shadow Color Intensity, 림/헤어 섀도). 색은 UE 톤매퍼에서 Tone Curve를 끄는 쪽을 권장하고, Specular 세기를 Bloom 친화적으로 제한한다.

## 3. Plana 현재 Toon 셰이딩과 비교

Plana는 **클러스터드 포워드** 경로(`PbrLit.slang`의 Uber-Shader, `ShadingModel == 2` → `ToonShading.slang`)이며 GBuffer가 없다. 깊이/스텐실 프리패스가 림·앞머리 그림자·눈썹 투과에 쓰인다. 룩은 `character_toon.toon.json` 프로필(`default`/`backlight`/`closeup`)로 핫 리로드된다.

| 기능 | MooaToon | Plana (`main` 40051bc) | 평가 |
| --- | --- | --- | --- |
| 통합 방식 | 디퍼드 + GBuffer 확장 + RT 히트 셰이더 | 포워드 Uber-Shader, 머티리얼 버퍼 직접 접근 | Plana가 유리: 비트 예산·RT 8장 제한이 없음 |
| Diffuse Ramp | 전역 아틀라스, 머티리얼이 **임의 행 인덱스** 선택, 모든 광원에 적용 | 파츠 역할별 8행 아틀라스(튜닝 값으로 2단 Ramp를 런타임 베이크), RGB=틴트·A=lit로 규약은 같음. 머티리얼 Ramp 텍스처는 RGB만 덮고 A는 무시 | 행이 역할에 고정되고 형태가 2단 smoothstep으로 제한됨 |
| 멀티 라이트 | 모든 광원이 같은 Ramp, 광원 타입별 Shadow Color 기여 제어 | 키 광원 1개만 Ramp·얼굴 SDF, 나머지 로컬 라이트는 고정 밴드 wrap + 림 | 무대 조명에서 색 광원이 Ramp 규칙을 따르지 않음 |
| Ramp 입력 | `min(NoL+오프셋, AO, 그림자)`, 오프셋/AO 픽셀 마스크, Post-Ramp 그림자 옵션 | half-Lambert + 머티리얼 상수 오프셋(`CustomParams.x`), `RampU *= Shadow*(1-HairShadow)`, AO는 앰비언트에만 50% | 픽셀 단위 그림자 마스크(ILM/라이트맵) 경로가 없음 |
| Specular | Specular Ramp(정규화된 GGX 세기 → LUT) | 하드코딩 `smoothstep(0.15,0.45)` 밴드 GGX + MatCap | 형태 조절 불가 |
| 셀프 섀도 | RT + 파츠 ID로 자기 그림자/교차 그림자 제거, 대체로 깊이 바이어스 | 4-CSM(얼굴은 smoothstep으로 완화만) | 얼굴·목 지저분한 셀프 섀도 제어 수단 없음 |
| 얼굴 SDF | 정점별 베이크 정면 방향, 멀티 라이트 | 헤드 본 기반 인스턴스 정면/우측, 키 광원 1개, 구면 법선 폴백 | 기능 동등, 멀티 라이트 없음(대신 본 기반이라 베이크 불필요) |
| 앞머리 그림자 | 깊이 테스트 + **샘플 픽셀이 머리카락인지 ID 확인** | 깊이 테스트만(`SampleToonSceneViewDepth`), 헤어 스텐실은 눈 투과에만 사용 | 손·모자·소품도 "앞머리 그림자"를 드리움 |
| 림라이트 | 화면 공간 깊이 오프셋, 텍스처/정점색 국소 폭 | 같은 방식, 머티리얼 상수 배율(`ToonParams.y`)만 | 국소 폭 마스크 없음 |
| 외곽선 | 스무딩 법선(UV3/4), 정점색 A, 픽셀 월드 크기 → **폭 커브** | 스무딩 법선(쿠커, 옥타헤드럴), 정점색 A, 픽셀 월드 크기 × 상수 + 월드 최대 폭 + 거리 페이드 | 핵심 동등. 거리별 폭 곡선만 선형 |
| 모프와 법선 | 메시별 모프 법선 세기 0 옵션 | 모프 법선 델타(`MRNM`) 항상 적용 | 표정 시 얼굴 음영 튐 가능성 |
| 헤어 하이라이트 | 베이크 탄젠트 Kajiya-Kay + 마스크 + Specular Ramp | 월드 업을 표면에 투영한 2-로브 Kajiya-Kay | 링 모양을 아트가 제어할 수단 없음 |
| 간접광 | GI Directionality(Lumen↔SH DC) + 색/세기 덮어쓰기 | `IblFlatten`(법선을 위쪽으로 lerp한 조도 큐브 샘플) | 개념 유사, 하늘색이 섞이는 방식 차이 |
| 포스트 | UE 톤매퍼 + Tone Curve 0 권장 | ACES/AgX/Neutral/GT + 3D LUT + 컬러 그레이딩, Bloom, DoF | Plana 쪽이 이미 충분 |

## 4. Plana에 도입할 만한 것 (우선순위)

### P1. 바로 가치가 큰 것
1. **로컬 라이트도 Ramp 아틀라스로 평가 + 광원별 "Shadow Color 기여" 계수**
   - `EvaluateLocalLightsToon`의 고정 밴드(`smoothstep(0.45,0.65)` + 0.15 wrap) 대신 키 광원과 같은 Ramp 행을 샘플하고, 각 광원(또는 광원 타입)에 `ShadeContribution`(기본 0, 키 광원 1)을 둔다. 포워드라 비용은 광원당 텍스처 샘플 1회.
   - 효과: M7 무대 조명에서 색 광원 경계가 캐릭터 Ramp와 같은 계단으로 떨어지고, 광원이 많아도 뒷면 과노출이 없다.
2. **앞머리 그림자에 "가린 픽셀이 머리카락인지" 판정 추가**
   - 이미 프리패스 스텐실에 "가장 앞 불투명 표면이 머리카락" 비트가 있다. 스텐실 전용 뷰를 바인드리스로 노출해 오프셋 위치에서 확인하면 된다. 현재는 손·소품·마이크가 얼굴에 가짜 앞머리 그림자를 만든다.
3. **픽셀 단위 그림자 마스크(Ramp Offset / AO 채널)**
   - 머티리얼에 마스크 텍스처 1장 + 채널 선택(`.cook.json`)을 두고 `U = min(halfLambert + Offset(mask), AO(mask), Shadow)`로 바꾼다. HoYoverse 계열 모델의 라이트맵(ILM) 텍스처와 MMD 변환 모델에 바로 쓸 수 있다.
   - 같은 김에 `RampU *= Shadow` 곱을 `min`으로 바꾸는 것을 검토(곱은 PCF 반그림자에서 밝은 면을 깊은 그림자 쪽으로 당긴다). 골든 이미지가 바뀌므로 별도 PR로.

### P2. 표현 폭을 넓히는 것
4. **Ramp 행을 머티리얼이 고르게 하기**: 역할 고정 8행 대신 `.toon.json`/`.cook.json`에서 `ramp_row`를 지정하고, 아틀라스를 "튜닝 파라미터 행 + 아트가 그린 PNG 행"의 혼합으로 확장. 머티리얼 Ramp 텍스처의 A 채널도 `RampLit`에 반영해 규약을 맞춘다.
5. **Specular Ramp**: 밴드 GGX의 `smoothstep` 대신 정규화한 GGX 세기를 U로 한 Specular Ramp 행. Bloom 폭주를 막는 세기 상한도 함께.
6. **얼굴 모프 법선 무시 옵션**: 메시/서브메시 단위 `morph_normal_weight`(얼굴 0) 쿠커 옵션. 구면 법선 블렌드가 0.8이라 영향은 작지만 `closeup` 프로필에서 눈에 띌 수 있다.
7. **외곽선 거리 커브**: `ToonOutlineParams`의 선형 폭 대신 픽셀 월드 크기 → 폭 1D LUT(프로필 튜닝 값 몇 개로 베이크). 클로즈업과 원경 무대 샷을 한 프로필로 커버하기 쉬워진다.
8. **림 국소 폭 마스크**: 정점색 채널 또는 마스크 텍스처 채널로 림 폭 배율.

### P3. 장기 또는 선택
9. **캐릭터 셀프 섀도 제어(래스터 방식)**: RT 없이 셰도 맵에 캐스터 파츠 ID를 함께 기록(예: 캐릭터 전용 셰도 맵 R16 + ID)하고 수신 측 ID와 비교해 "자기 파츠 그림자 무시"를 구현. 우선은 MooaToon의 대체안처럼 Toon 수신 전용 광원 공간 바이어스(m 단위)로 시작할 수 있다.
10. **베이크 탄젠트 헤어 하이라이트**: 쿠커가 UV 채널의 커스텀 탄젠트를 읽어 `Strand` 대신 사용(없으면 현행 월드 업 폴백). 탄젠트 전사는 MMD 변환용 Blender 헤드리스 스크립트에 단계로 추가.
11. **Post-Ramp 그림자 옵션**: M13 시간대·대기 단계에서 구름 그림자가 들어올 때 캐릭터와 배경의 그림자 일관성을 위해 필요.
12. **룩뎁 규약 문서화**: "키 광원 세기 π·흰색, 이진 Ramp 기본, Shade Color 우선 vs IBL 우선" 같은 캐릭터 룩뎁 절차를 `character_toon.toon.json` 프로필 작성 가이드로 정리. Plana는 `DirectLight = Radiance * Scale / π`라 같은 규약이 그대로 성립한다.

### 도입하지 않는 것
- GBuffer 확장, 파라미터를 PPV로 몰아내는 구조: 포워드인 Plana에는 필요 없는 제약 회피책이다.
- RT 필수 셀프 섀도: Plana에 하드웨어 RT 경로가 없고, P3-9의 래스터 방식이 같은 목적을 달성한다.
- Houdini 의존 파이프라인: Plana는 쿠커 + Blender 헤드리스 스크립트로 같은 베이크(스무딩 법선은 이미 쿠커가 함)를 한다.

## 5. 요약

Plana의 M6 Toon은 MooaToon의 핵심 기법(Ramp의 RGB/A 규약, 얼굴 SDF, 화면 공간 림·앞머리 그림자, 스무딩 법선 외곽선, 픽셀 월드 크기 보정)을 이미 대부분 갖고 있고, 포워드 구조라 MooaToon이 GBuffer 때문에 겪는 제약도 없다. 차이는 **"모든 광원이 같은 Ramp를 따른다"** 와 **"아트가 픽셀 단위로 경계를 제어한다(마스크·Ramp 행·Specular Ramp)"** 두 축에 있다. 가장 먼저 할 일은 로컬 라이트 Ramp 통일, 앞머리 그림자 머리카락 판정, 그림자 마스크 채널의 세 가지다.
