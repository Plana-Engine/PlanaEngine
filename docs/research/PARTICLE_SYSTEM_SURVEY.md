# 현대 파티클 시스템 구조 조사

기준: PlanaEngine `main` 9512b54(C++로 만들던 때) · 범위: 다른 엔진의 파티클 구조 조사와 파티클 기반 결정의 근거.
결정 자체는 ROADMAP "모든 게임에 걸친 결정"과 ARCHITECTURE "파티클"이 원본입니다.

## 1. 질문과 결론

질문: 기본 파티클에서 현대적인 파티클 시스템의 기반을 다지려면 무엇을 지금 정하고 무엇을 미뤄야 하는가?

결론:

- 조사한 엔진 네 곳(Unreal Niagara, Unity VFX Graph, Godot 4, Bevy Hanabi)은 모두 **재사용하는 이펙트 에셋**과 **단계별 모듈 목록**이라는 같은 뼈대를 씁니다.
  이 두 가지와 값 표기, 컴포넌트·게임 API 이름은 데이터가 쌓인 뒤 바꾸면 마이그레이션이 필요하므로 처음에 정했습니다.
- 노드 그래프와 식 언어는 두지 않습니다.
  JSON으로 AI가 고칠 때 연결선이 오해의 원인이 되고, Editor 범위 상한(저작 UI 없음)과도 맞지 않습니다.
  Hanabi의 모디파이어와 Niagara의 가벼운(stateless) 이미터처럼 정해진 단계에 `"type"`이 붙은 모듈을 나열합니다.
- 시뮬레이션은 GPU가 기본입니다(사용자 결정).
  Debug 빌드에서도 속도가 같고, 날씨 파티클에서 다시 만들 필요가 없으며, Godot처럼 CPU·GPU 두 경로를 함께 유지하지 않습니다.
  파티클은 화면 전용이라 결정적일 필요가 없습니다.

## 2. 엔진별 구조

| | Unreal Niagara | Unity VFX Graph | Godot 4 | Bevy Hanabi |
|---|---|---|---|---|
| 저작 단위 | System 에셋 안에 Emitter 여러 개 | 그래프 에셋 하나에 여러 흐름 | 노드 + 공유 가능한 ProcessMaterial 리소스 | `EffectAsset` |
| 모듈 모델 | 단계별 모듈 스택(Emitter/Particle Spawn·Update, Render), 커스텀 HLSL 모듈 | 컨텍스트(Spawn → Initialize → Update → Output) 안의 블록 | 고정 파라미터 머티리얼, 또는 파티클 셰이더 | init/update/render 모디파이어 + 식 모듈 |
| 시뮬레이션 | 이미터마다 CPU 또는 GPU. 5.4부터 고정 모듈만 쓰는 가벼운 이미터 | GPU 전용 | GPU 위주, CPU판은 기능 동결 | GPU 컴퓨트 전용 |
| 이벤트 | 죽음·충돌·위치 이벤트로 다른 이미터 방출 | GPU 이벤트(죽을 때, 부딪힐 때) | 서브 이미터 | 자식 이펙트 |
| 충돌 | CPU 레이, GPU 깊이 버퍼·거리장 | 도형·SDF·깊이 버퍼 | 충돌 노드(상자·구·SDF·높이맵) | 아직 없음 |
| 밖에서 바꾸는 값 | User Parameters | Exposed Properties | 셰이더 uniform, 노드 속성 | Properties |

엔진별 메모:

- **Niagara**: 가벼운(stateless) 이미터는 스크립트와 파티클별 메모리 없이 정해진 모듈(Initialize Particle, Shape Location, Acceleration, Drag, Scale Size, Sub UV 등)만 씁니다.
  대부분의 경우 일반 이미터보다 훨씬 싸다고 Epic이 설명합니다.
  고정 모듈만으로 많은 이펙트를 만들 수 있다는 근거입니다.
- **VFX Graph**: Unity 6에서 충돌 블록이 하나로 모였고(구·상자·원뿔·튜브·평면·SDF), 충돌 시 반응을 Collide/Trigger/Kill로 고르며, URP·HDRP에서 깊이 버퍼 충돌을 씁니다.
- **Godot**: 4.2 리팩터에서 CPU판을 기능 동결하고 GPU판만 키우기로 했습니다.
  두 경로의 기능을 맞추기가 어려웠고, 가속도 기반 물리 움직임이 스타일라이즈드 이펙트에는 다루기 불편했다는 것이 이유입니다.
- **Hanabi**: 0.19(Bevy 0.19 대응)까지 GPU 컴퓨트 전용이며, 충돌은 아직 구현되지 않았습니다.

## 3. 프라나 엔진에 가져온 것

- 이펙트 파일 하나 = 이름 붙은 이미터 여러 개(Niagara System).
- 단계 `spawn`/`init`/`update`/`render`와 `"type"` 모듈 목록(Hanabi, Niagara 가벼운 이미터).
  로더가 이미터마다 평평한 설명 하나로 접어, CPU든 GPU든 같은 고정 함수를 돌립니다.
- 값 표기 4종(상수, 무작위 범위, 수명 곡선, 색 그라디언트): 네 엔진이 모두 같은 개념을 씁니다.
- 이름 붙은 파라미터(Niagara User Parameters, VFX Graph Exposed Properties).
- 툰 화면을 고려해 `lighting`을 `Unlit`/`Lit` 열거형으로 둡니다.
  애니메 스타일 이펙트는 대부분 Unlit + 발광이며, 툰 램프 조명은 값 추가로 넣을 수 있습니다.

## 4. 미룬 것과 이유

| 항목 | 이유 |
|---|---|
| 표면 충돌 | 파편이 바닥을 뚫는 것이 눈에 띌 때. GPU 깊이 버퍼 방식이 후보 |
| 이벤트·서브 이미터 | 충돌과 함께 |
| 리본·트레일, 메시 파티클 | 검기·궤적이 필요할 때 render 타입 추가 |
| 빛을 내는 파티클 | 불꽃이 주변을 비춰야 할 때 |
| 순서 무관 투명(OIT) | 대부분의 게임이 기본으로 쓰지 않음. 반투명 메시와 이미터 단위로 섞어 정렬하고 `sort_priority`로 보정 |
| 메시 이펙트(UV가 흐르는 메시 + 전용 셰이더) | 원신·명조식 스킬 이펙트의 상당 부분. 파티클과 별개 기능 |

## 5. 출처

- [Niagara Lightweight Emitters overview (Epic)](https://dev.epicgames.com/documentation/en-us/unreal-engine/niagara-lightweight-emitters-overview)
- [bevy_hanabi README](https://github.com/djeedai/bevy_hanabi)
- [Godot: Progress report, state of particles](https://godotengine.org/article/progress-report-state-of-particles/)
- [Unity 6: Collision improvements in VFX Graph](https://discussions.unity.com/t/unity-6-collision-improvements-in-vfx-graph/1557951)
- [VFX Graph 17 (Unity 6) what's new](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.0/manual/whats-new-17.html)
