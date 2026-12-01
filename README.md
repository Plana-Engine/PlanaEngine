# PlanaEngine

**PlanaEngine**은 실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 제작을 목표로 설계된 **AI-First 자체 개발 게임 엔진**입니다.

## Core Pillars
- **AI-First Architecture**: 선언적 텍스트 씬 포맷(`.scene.json`), Live Tuning(`.json`), Headless-First 결정적 시뮬레이션, 내장 CLI/MCP 제어 평면(`plana::agent`), 자동 시각 회귀 검증(Golden Image Diff)
- **AAA Open-World & Multiplayer Ready**: C++20, 실용적 하이브리드 ECS, 멀티스레드 잡 시스템, 64-bit 월드 좌표계(`WorldPos64`), CPU 전용 비동기 에셋 스트리밍(`plana::asset` + Content-Addressed `.passet`), Headless 전용 서버 겸용 `plana::runtime`
- **Modern Explicit Graphics & Tooling**: Windows 우선 · Vulkan 1.3 단일 백엔드(`plana::rhi`: Dynamic Rendering, Sync2, Bindless Free-List, Timeline Deferred Deletion, Compute & `DrawIndexedIndirectCount`) · Slang 셰이더 · GPU-Driven Bindless PBR / Split-Sum IBL / 4-Cascade CSM / Auto-Exposure / ToneMap(`ACES`/`AgX`/`Neutral`) / `FXAA`·`TAA` / 선택 실루엣 외곽선(`SelectionOutline`) · 경량 런타임 DevTools(`plana::devtools`)

## Quick Start (Configure → Build → Test)

- **Windows 원클릭 통합 실행기** (터미널 `cd` 불필요):
  - 루트의 `run_plana.bat` 더블클릭: 대화형 실행기 및 별도 실시간 로그 창 오픈
  - **3D 뷰포트 / 샌드박스 조작법**:
    - `마우스 우클릭 누른 채 이동`: 시점 회전
    - `W / A / S / D`: 전후좌우 이동
    - `마우스 우클릭 누른 채 E / 숫자패드 9 / Page Up`: 상승
    - `마우스 우클릭 누른 채 Q / 숫자패드 7 / Page Down`: 하강
      (키 변경: `content/config/input_bindings.json`의 `FreeCam` 컨텍스트 `fly_up` / `fly_down`, 재시작 없이 반영)
      (키 변경: `content/config/input_bindings.json`의 `FreeCam` 컨텍스트 `fly_up` / `fly_down`, 재시작 없이 반영)
    - `Left Shift`: 고속 이동
  - **실시간 수정(Live Hot-Reload) 확인용 데이터 파일** (창/DevTools가 켜진 채로 저장하면 재시작 없이 즉시 반영):
    - `content/scenes/m5_humanoid_showcase.scene.json`: VRM 1.0 55본·이종 리타게팅·모듈형 파츠·표정 모프·계단 Foot IK 쇼케이스 씬
    - `content/scenes/m6_character_{sidelight,backlight,closeup}.scene.json`: 서브컬처 Toon 서브프로필·외곽선·SpringBone·DoF/Bloom/색보정 쇼케이스 씬 3종
    - `content/scenes/m4_vehicle_sandbox.scene.json`: 3인칭 캐릭터·4륜 차량 물리 드리프트 샌드박스 씬 (`plana_vehicle_sandbox.exe` 컨텐츠 모듈 연동)
    - `content/scenes/m3_pbr_showcase.scene.json`: glTF 2.0 PBR·Toon·4-CSM 그림자 쇼케이스 씬
    - `content/config/humanoid_locomotion.animgraph.json` / `content/config/humanoid_ragdoll.ragdoll.json`: 2D BlendSpace·상체 레이어 및 Jolt Ragdoll 질량·관절 한계 Live Tuning
    - `content/config/vehicle_tuning.json` / `content/config/vehicle_gameplay_tuning.json`: 순수 4륜 물리 제약 및 컨텐츠 계층 승하차·아케이드 주행 Live Tuning
    - `content/config/engine_tuning.json`: 카메라 속도, 시뮬레이션 배속, 톤매퍼(`Aces`/`Agx`/`Neutral`), 안티앨리어싱(`None`/`Fxaa`/`Taa`), 렌더 디버그 뷰, 스켈레톤 디버그 및 메시/애니메이션 LOD 토글

```powershell
# Windows (SDL3 Window + Dear ImGui DevTools + Cooker + Headless + Automated Tests)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug

# Pure Headless (No SDL3 / ImGui dependency + Automated Tests)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug

# Release Build + 1080p PBR/CSM/IBL Stress Benchmark (>= 60 FPS gate)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/benchmark_m3.ps1

# Cook glTF 2.0 / VRM (.gltf/.glb/.vrm) into Content-Addressed .passet + .avatar.json + asset_manifest.json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/mpfb2_human/mpfb2_human.glb --output content/cooked --prefix mpfb2_human --json
.\build\windows-debug\bin\plana_cooker.exe --input content/models/vroid_sample_a/vroid_sample_a.vrm --output content/cooked --prefix vroid_sample_a --json

# Launch Dear ImGui DevTools (M5 Humanoid Showcase + Live Tuning)
.\build\windows-debug\bin\plana_devtools.exe --content-root content --scene scenes/m5_humanoid_showcase.scene.json

# Launch Content-Layer Vehicle Sandbox (IGameModule: enter/exit, arcade assists, steering Hand IK)
.\build\windows-debug\bin\plana_vehicle_sandbox.exe --window --content-root content

# Run Headless M5 Humanoid Showcase offscreen render & Golden Image SSIM/RMSE verification
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene scenes/m5_humanoid_showcase.scene.json --frames 4 --width 320 --height 240 --golden tests/golden/m5_humanoid_showcase_320x240.png

# Start native Model Context Protocol (MCP) server over stdio for AI coding agents
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
```

## Documentation
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)

## Status
- 현재 단계: **M5 완료 + 엔진/컨텐츠 경계 분리 완료** (VRM 1.0 호환 55본 표준 휴머노이드 아바타 `.avatar.json` 및 `.vrm`/Mixamo glTF 자동 쿠킹, 이종 리그 리타게팅·2D BlendSpace·상체 Bone Mask/Additive·Root Motion·본 소켓, 계단/경사로 Foot IK·Look-At IK·범용 Hand IK, 11-림브 `JPH::Ragdoll` 충돌 전환·기상, 스파스 GPU Morph Target·`AlphaMode::Blend` 반투명 패스·Zero-Copy 모듈형 파츠·56 휴머노이드 LOD 60 FPS, `plana::gameplay` `IGameModule` + `TuningDomainRegistry` + `samples/vehicle_sandbox` 컨텐츠 분리 및 1,000프레임 결정성 검증 완료 · **M6 Subculture Character Rendering & Secondary Physics 착수 준비**)
