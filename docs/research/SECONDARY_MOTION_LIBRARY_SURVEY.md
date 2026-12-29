# 본 흔들림(2차 모션) 오픈소스·범용 선택지 조사

기준: PlanaEngine `main` fed9a98(C++로 만들던 때) · 범위: 조사만, 엔진 코드 변경 없음

## 1. 질문과 결론

질문: KawaiiPhysics 말고 머리카락·치마·장신구 흔들림에 쓸 수 있는 오픈소스나 범용 선택지가 더 있는가?

결론:

- **그대로 가져다 쓸 만한 엔진 독립 C++ "본 흔들림 전용" 라이브러리는 사실상 없습니다.**
  이 분야 구현은 거의 다 특정 엔진의 플러그인(Unity, Unreal, Godot)이거나, 범용 물리 엔진(Bullet, Jolt)의 강체·소프트바디 기능을 쓰는 방식입니다.
- 가장 범용적인 것은 라이브러리가 아니라 **스펙**입니다: VRM의 `VRMC_springBone-1.0`과 `VRMC_springBone_extended_collider-1.0`(둘 다 MIT).
  Plana의 `SpringBoneSolver`는 이미 앞의 것을 기반으로 합니다.
- 추천: **현재 자체 솔버를 유지**하고, 아래 2.1~2.3의 오픈소스에서 *기능 설계만* 빌려옵니다.
  MMD 원본과 똑같은 흔들림이 꼭 필요하다고 확인되면(Stage 1 비교 스크린샷 S3) 그때 Jolt 강체 기반 "MMD 호환 모드"를 별도로 검토합니다.

## 2. 후보 목록

### 2.1 VRM SpringBone 계열 (Plana와 같은 방식: 체인별 Verlet + 구/캡슐 콜라이더)

| 이름 | 언어 / 대상 | 라이선스 | 메모 |
|---|---|---|---|
| [VRMC_springBone-1.0 스펙](https://github.com/vrm-c/vrm-specification/tree/master/specification/VRMC_springBone-1.0) | 스펙 | MIT | Plana가 이미 따름. 조인트·체인·`center` 공간 정의 |
| [VRMC_springBone_extended_collider-1.0](https://github.com/vrm-c/vrm-specification/tree/master/specification/VRMC_springBone_extended_collider-1.0) | 스펙 | MIT | **inside 구/캡슐**(관절을 안에 가둠) + **평면 콜라이더**. 바닥·치마 안쪽 제한에 유용 |
| [UniVRM](https://github.com/vrm-c/UniVRM) | C# / Unity | MIT | 참조 구현. 엔진 종속 |
| [three-vrm](https://github.com/pixiv/three-vrm) | TS / three.js | MIT | 읽기 쉬운 참조 구현 |
| [Godot `SpringBoneSimulator3D`](https://docs.godotengine.org/en/stable/classes/class_springbonesimulator3d.html) | C++ / Godot 4.4+ | MIT | 엔진 종속이지만 C++이라 가장 가까운 참조. **조인트별 값을 커브로 지정**(stiffness/drag/gravity/radius), 조인트별 **회전 축 제한**(힌지), 콜라이더 구·캡슐·평면 + `inside`. Y자 분기 체인은 미지원 |
| [VRM.h](https://github.com/infosia/VRM.h) | C 헤더 | MIT | VRM 데이터 구조 정의만, 시뮬레이션 없음 |

### 2.2 Dynamic Bone 계열 (같은 의사 물리, 기능이 더 많음)

| 이름 | 언어 / 대상 | 라이선스 | 메모 |
|---|---|---|---|
| [KawaiiPhysics](https://github.com/pafuhana1213/KawaiiPhysics) | C++ / UE 5.3~5.8 | MIT | 이전 답변 참조. 빌릴 것: **BoneConstraint**(체인 사이 거리 유지 → 치마가 다리를 뚫지 않게), **SyncBone**(다리 같은 애니 본을 시뮬에 반영), 평면 콜라이더, 축별 각도 제한, 프로시저럴 바람 |
| Dynamic Bone | C# / Unity, 유료 | 상용 에셋 | 업계 표준 격. 참고만 |
| [Magica Cloth 2](https://assetstore.unity.com/packages/tools/physics/magica-cloth-2-242307) | C# / Unity(Burst·Jobs), 유료 | 상용 에셋 | BoneCloth(본 격자를 천처럼) + MeshCloth. 치마를 "본 체인 묶음"이 아니라 **본 격자(가로 연결 포함)**로 푸는 점이 핵심 아이디어. 참고만 |

### 2.3 MMD 원본 방식 (강체 + 6DOF 스프링 조인트)

| 이름 | 언어 / 대상 | 라이선스 | 메모 |
|---|---|---|---|
| [Bullet Physics](https://github.com/bulletphysics/bullet3) | C++ | zlib | MMD 본체가 쓰는 엔진(Bullet 2.x). PMX 강체·조인트를 그대로 넣으면 원본과 가장 비슷 |
| [Saba](https://github.com/benikabocha/saba) | C++ / OpenGL·DX11·Vulkan 뷰어 | MIT | PMD/PMX/VMD 로더 + Bullet 물리. **엔진 독립 C++ MMD 재생 구현으로는 가장 깔끔한 참조**. 강체 모드(본 추종 / 물리 / 물리+본 위치) 처리 코드 참고 가치 큼 |
| [nanoem](https://github.com/hkrn/nanoem) | C/C++ | MIT(코어) / MPL(앱) | MMD 호환 편집기. 같은 Bullet 방식 |
| [babylon-mmd](https://github.com/noname0310/babylon-mmd) | TS + Rust/WASM | MIT | 웹용이지만 Bullet을 WASM으로 직접 붙여 MMD 재현에 공을 들인 구현. 워밍업·리셋 처리 참고 |
| [mmd_tools (Blender)](https://github.com/MMD-Blender/blender_mmd_tools) | Python / Blender | GPL-3 | 코드 복사 금지(GPL). 비교 기준 영상용으로만 |

### 2.4 범용 물리 엔진의 천·머리카락 기능

| 이름 | 라이선스 | 메모 |
|---|---|---|
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) (이미 `plana::physics`가 사용) | MIT | 소프트바디: **스킨드 제약**(스키닝된 메시 기준으로 정점 이동 제한), LRA(테더), 이면각 굽힘, Cosserat rod(v5.4). v5.6에 **GPU 가닥 머리카락 시뮬** 추가(릴리스 노트에 "아직 작업 중" 명시). 메시 천(긴 치마·망토)용이지 본 체인용은 아님 |
| [NvCloth](https://github.com/NVIDIAGameWorks/NvCloth) | NVIDIA Source Code License (1-Way Commercial) | 소스 공개지만 일반 오픈소스 라이선스 아님. 비추천 |
| [PositionBasedDynamics](https://github.com/InteractiveComputerGraphics/PositionBasedDynamics) | MIT | XPBD 연구용 라이브러리. 게임 런타임용으로는 무거움 |

### 2.5 상용 엔진 내장 (참고만, 이식 불가)

- Unreal: AnimDynamics 노드, RigidBody AnimNode(Physics Asset을 애님 그래프 안에서 시뮬), Chaos Cloth.
  Epic EULA라 코드 차용 불가.
- Unity: 내장 Cloth(구 PhysX 기반).
  본 흔들림 기능은 없어서 위 유료 에셋이 쓰임.

## 3. Plana에 맞는 선택

기준: C++, 결정적 고정 틱, `plana::anim`은 `plana::physics`(Jolt)에 의존하지 않음, 툰 MMD 무대, AI가 오해하기 쉬운 복잡한 설계 피하기.

| 선택지 | 맞는 점 | 안 맞는 점 | 판단 |
|---|---|---|---|
| **A. 자체 SpringBone 유지 + 기능 차용** | 이미 있음, 결정적, 의존성 0, 파라미터 단순 | MMD 원본과 완전히 같지는 않음 | **추천** |
| B. Saba식 Bullet 강체 모드 추가 | MMD 원본과 가장 비슷 | 물리 엔진 2개(Jolt + Bullet), 계층 규칙 위반 위험 | 비추천 |
| C. Jolt 강체·조인트로 MMD 강체 재현 ("MMD 호환 모드") | 엔진 하나 유지, 원본에 근접 | `plana::anim` 밖(physics 쪽 또는 둘을 잇는 게임 계층)에 둬야 함, 조인트 튜닝이 Bullet과 달라 똑같지는 않음 | Stage 1 비교에서 차이가 크면 그때 검토 |
| D. Jolt 소프트바디 (메시 천) | 긴 치마·망토 품질 | 툰 MMD 모델은 대부분 본 체인 리깅이라 맞는 모델이 적음, 비용 큼 | 나중에 필요할 때 |

### 3.1 A안에서 빌려올 기능 (우선순위 순)

현재 솔버에 이미 있는 것: VRM 체인, 구/캡슐 콜라이더, 관성 클램프, 텔레포트 리셋(`TeleportResetSpeedMps`), 결정적 바람, MMD 조인트 한계에서 온 최대 각도 원뿔.

1. **체인 사이 거리 제약** (KawaiiPhysics BoneConstraint, Magica BoneCloth의 가로 연결) — 치마가 다리 사이로 갈라지거나 뚫리는 문제에 가장 효과가 큼.
   PMX에서는 같은 층 강체를 잇는 가로 조인트에서 자동 생성 가능.
2. **inside 콜라이더 + 평면 콜라이더** (VRM extended collider 스펙 그대로) — 스펙이 있어 형식을 새로 정하지 않아도 됨.
3. **조인트별 값 커브** (Godot, KawaiiPhysics) — 체인 뿌리→끝 stiffness/drag 변화를 숫자 배열 대신 커브 하나로.
   PMX 변환 결과는 지금처럼 조인트별 값, 수동 튜닝용으로만 추가.
4. **축별 각도 제한(힌지)** (Godot `rotation_axis`, KawaiiPhysics Per Axis) — 앞머리·리본처럼 한쪽으로만 꺾여야 하는 부분.
5. **SyncBone** — 애니메이션 본 움직임을 콜라이더 외에도 반영. 1·2번으로 부족할 때만.

## 4. 출처

- VRM 스펙: <https://github.com/vrm-c/vrm-specification>
- Godot 클래스 문서 원본: `godotengine/godot` `doc/classes/SpringBoneSimulator3D.xml`, `SpringBoneCollisionPlane3D.xml`, `SpringBoneCollisionSphere3D.xml`(`inside`)
- KawaiiPhysics README (기능 목록, MIT): <https://github.com/pafuhana1213/KawaiiPhysics>
- Jolt 릴리스 노트: <https://jrouwe.github.io/JoltPhysics/md__docs_2_release_notes.html>
- Saba (MIT, Bullet 사용): <https://github.com/benikabocha/saba>
- nanoem 라이선스: <https://github.com/hkrn/nanoem>
- NvCloth 라이선스 파일: `NVIDIAGameWorks/NvCloth` `NvCloth/license.txt`
- Bullet 라이선스(zlib): <https://github.com/bulletphysics/bullet3>
- Magica Cloth 2: <https://assetstore.unity.com/packages/tools/physics/magica-cloth-2-242307>
