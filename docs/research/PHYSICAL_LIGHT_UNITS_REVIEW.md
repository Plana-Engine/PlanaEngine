# 광원 물리 단위(룩스·루멘·칸델라, EV100 노출) 도입 검토

작성일: 2026-12-03 · 기준: PlanaEngine `main` ab5acec · 관련: `engine/world/include/plana/world/Components.h`(광원 컴포넌트), `engine/world/include/plana/world/TuningStore.h`(노출·톤매퍼), `engine/render/shaders/LuminanceHistogram.slang`, `engine/render/shaders/ToneMap.slang`, `engine/render/shaders/ToonShading.slang`

> 이 문서는 **참고 자료**이고 결정 문서가 아니다. 도입 여부는 ROADMAP과 해당 PR에서 정한다.

> **결정 (2026-12-03)**: 아래 1절의 "지금은 도입하지 않는다" 권고와 달리, 사용자는 일관성(거리·시간은 이미 미터·초)을 이유로 **물리 단위로 통일**하기로 했다. 구현은 pre-exposure 방식이라 3·4절에서 걱정한 비용(툰 하한·블룸 재튜닝, fp16 넘침, 골든 재생성)이 생기지 않는다: 광원 값에 카메라 노출을 CPU에서 미리 곱하므로 렌더러가 보는 값은 이전과 같다. 규칙은 `docs/ARCHITECTURE.md` "광원 물리 단위", AGENTS.md 규칙 20.

## 1. 결론

**지금은 전면 도입하지 않는다.** 광원 세기는 지금처럼 단위 없는 값(태양 ≈ 1~3 기준)을 유지하고, 대신 Unreal에서 비용이 싸고 효과가 큰 부분만 가져온다.

- 가져올 것(저비용): 노출을 **EV 기준 용어로 정리**(자동 노출 최소·최대 EV, 노출 보정 EV를 분리), 광원 세기 단위의 **문서화**("태양 Intensity 1 = 기준 조도, 로컬 광원은 1 m에서 같은 단위").
- 미룰 것(고비용): 룩스/루멘/칸델라 저장, EV100 카메라 노출, 사전 노출(pre-exposure). 사실적인 배경·실내외 전환 같은 수요가 생기면 그때 다시 본다.

이유는 3절의 비용이 크고, Plana의 주 용도(툰 캐릭터·무대 연출)에서 얻는 이득이 작기 때문이다.

## 2. 현재 Plana

| 항목 | 현재 값·동작 | 근거 |
| --- | --- | --- |
| 태양 | `DirectionalLightComponent::Intensity` 기본 1.0, 씬에서 1.5~3.8 | `Components.h`, `content/scenes/*.scene.json` |
| 점·스포트 | 1 m 기준 복사 휘도 배율(역제곱, `RangeM`에서 0으로), 태양과 같은 단위. 기본 10 / 20, 무대 씬 40~160 | `Components.h` 주석 |
| 앰비언트 | `IblIntensity` 배율 | `EnvironmentComponent` |
| 자동 노출 | 휘도 히스토그램, log2 범위 -8~+6, 목표 0.18/평균 휘도, **노출 배율 0.15~4로 고정 클램프** | `LuminanceHistogram.slang`, `RendererGpuTypes.h` |
| 수동 노출 | `ManualExposureEv`(0 = 배율 1), 자동일 때는 보정값으로도 씀 | `TuningStore.h`, `Renderer.cpp` |
| 톤매퍼 | ACES(기본) / AgX / Neutral / GT | `TuningStore.h` |
| 툰 셰이딩 | `DirectLightScale`, `AmbientScale`, **`MinShadowLight`(절대값 하한)** | `ToonShading.slang`, `RenderLookTuning` |
| 블룸 | `BloomThreshold` 1.0(노출 후 값 기준이 아닌 절대 휘도 기준이면 단위에 묶임) | `post_process.postprocess.json` |
| 골든 이미지 | `tests/golden/` 17장 | |

즉 지금 단위는 "태양 ≈ 1, 장면 평균 휘도 ≈ 0.04~16"에 맞춰져 있고, 노출·블룸·툰 하한이 모두 이 범위를 전제로 한다.

## 3. 다른 엔진

| 엔진 | 기본 단위 | 비고 |
| --- | --- | --- |
| Unreal Engine 5 | 물리 단위 기본: 방향광 lux, 점·스포트 cd(또는 lm), 노출 EV100, "Extend Default Luminance Range" 기본 켜짐 [공식] | 실제 태양(~100,000 lux)을 쓰면 하늘·노출을 함께 맞춰야 하고, 포럼에 "너무 밝다 → 0.05로 낮췄다" 같은 혼란 사례가 많다 [제3자] |
| Bevy | 물리 단위 기본: `DirectionalLight::illuminance`(lux), `PointLight::intensity`(lumens), 카메라 `Exposure`(EV100) [공식 소스] | 예제마다 lux 상수(`light_consts::lux::*`)를 씀 |
| Godot 4 | **기본은 단위 없는 `light_energy` 배율**, 물리 단위는 프로젝트 설정에서 켜는 선택 기능 [공식] | 문서에서 "기존 프로젝트 전환은 조명을 거의 다시 잡아야 한다"는 취지로 안내 [공식] |
| 툰 계열 게임(원신 등 Unity 자체 개조) | 공개된 물리 단위 사용 근거 없음 [추정] | 툰 셰이딩은 램프·하한·색으로 아트 디렉션하는 구조라 절대 휘도에 덜 의존 |

## 4. 이득과 비용

**이득**
- 실제 값 표(맑은 날 100,000 lux, 60 W 전구 ≈ 800 lm)를 그대로 쓸 수 있어 AI·사람 모두 "얼마나 밝게"를 근거 있게 정할 수 있다.
- 실내↔실외처럼 밝기 차가 수천 배인 장면 전환에서 노출이 자연스럽다.
- Bevy·Unreal 자료를 단위 변환 없이 참고할 수 있다.

**비용**
- 씬 13개의 모든 광원 값 변환 + 각 씬의 노출 재조정. 단순 배율 변환으로는 무대 씬의 "보기 좋음"이 유지되지 않을 수 있다.
- 자동 노출 다시 짜기: log2 범위(-8~+6)와 배율 클램프(0.15~4)가 물리 휘도(수만 cd/m²)를 못 담는다. EV100 변환, 범위·클램프 재설계 필요. fp16 HDR 타깃 정밀도를 위해 사전 노출(pre-exposure)도 사실상 필요.
- 툰 셰이딩: `MinShadowLight` 같은 절대 하한, 림·스펙큘러 배율이 지금 범위에 맞춰 튜닝돼 있다. 물리 단위에서는 "노출 후 값" 기준으로 바꾸거나 다시 튜닝해야 한다. 툰 룩은 어차피 아트 디렉션 값이라 물리 단위의 장점이 거의 안 나온다.
- 블룸 임계값, 볼류메트릭 빔 밝기(`VolumetricScale`), 하늘 밝기도 함께 이동.
- 골든 17장 전부 재생성.
- AI 작업성: 숫자가 1~100에서 10⁰~10⁵로 넓어져 한 자리 실수가 큰 노출 차이로 이어진다. 툰 장면에서는 "태양 1.5, 키 라이트 60" 같은 상대값이 오히려 다루기 쉽다.

## 5. 지금 할 만한 저비용 항목(승인 필요, 미착수)

1. `ManualExposureEv`를 "수동 노출 EV"와 "노출 보정 EV"로 분리하고, 자동 노출 클램프(현재 하드코딩 0.15~4)를 `AutoExposureMinEv`/`MaxEv` 튜닝 값으로 꺼낸다(Unreal의 Min/Max EV100과 같은 개념, 단위만 상대 EV).
2. `Components.h`·ROADMAP에 광원 단위 규칙을 한 줄로 적는다(태양 Intensity 1 = 기준 조도, 점·스포트는 1 m에서 같은 단위).
3. 나중에 물리 단위가 필요해지면 Godot처럼 **선택 모드**로 넣는다: 저장은 기존 상대값을 유지하고, "1 상대 단위 = N lux" 환산 계수 하나로 에디터 표시·입력만 물리 단위로 보여주는 방식이 마이그레이션 비용이 가장 적다.

## 6. 출처

- Unreal: [Using Physical Lighting Units](https://dev.epicgames.com/documentation/en-us/unreal-engine/using-physical-lighting-units-in-unreal-engine), [포럼: 100,000 → 0.05](https://forums.unrealengine.com/t/sun-sky-appears-overexposed-change-directional-light-intensity-from-100-000-to-0-05-seems-to-fix-things/267245), [포럼: 물리값 vs 게임 스케일](https://forums.unrealengine.com/t/benefits-of-physically-based-lighting-values-vs-game-scaled-values-in-ue5/2743798)
- Bevy: [bevy_light 0.18.1 directional_light.rs](https://docs.rs/crate/bevy_light/0.18.1/source/src/directional_light.rs), [lighting 예제](https://bevy.org/examples/3d-rendering/lighting/)
- Godot: [Physical light and camera units](https://docs.godotengine.org/en/stable/tutorials/3d/physical_light_and_camera_units.html)
