# PlanaEngine

**PlanaEngine**은 GTA급 AAA 오픈월드 게임 제작을 최종 목표로 설계된 **AI-First 자체 개발 게임 엔진**입니다.

## Core Pillars
- **AI-First Architecture**: 선언적 텍스트 씬 포맷, Headless-First 결정적 시뮬레이션, 내장 CLI/MCP 제어 평면(`plana::agent`), 자동 시각 회귀 검증(Golden Image Diff)
- **AAA Open-World & Multiplayer Ready**: C++20/23, 실용적 하이브리드 ECS, 잡 시스템, 64-bit 월드 좌표계, 비동기 월드 스트리밍, Headless 전용 서버 겸용 `plana::runtime` / `plana::net`
- **Modern Explicit Graphics & Stack**: Windows 우선 · Vulkan 1.3 단일 백엔드 (얇은 `plana::rhi` 경계 + Slang 셰이더) · SDL3 · vcpkg

## Quick Start (Configure → Build → Test)

```powershell
# Windows (SDL3 Window + Headless + Tests)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug

# Pure Headless (No SDL3 dependency + Tests)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug

# Run Headless CLI for 10 frames with JSON state inspection
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect

# Run Headless Vulkan 1.3 offscreen render & Golden Image SSIM/RMSE verification
.\build\windows-debug\bin\plana.exe --headless --scene cube --frames 10 --width 320 --height 240 --golden tests/golden/rotating_cube_tick10_320x240.png --capture build/capture.png

# Run real-time SDL3 + Vulkan 1.3 windowed rendering
.\build\windows-debug\bin\plana.exe --window --scene cube
```

## Documentation
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)

## Status
- 현재 단계: **M1 완료** (`plana::rhi` Vulkan 1.3 백엔드, Slang→SPIR-V 리플렉션 파이프라인, `plana::render` 및 Render Graph v1, 실시간 윈도우 렌더링, Headless 오프스크린 Golden Image Diff 자동 검증 구축 완료 · M2 ECS & Agent Control Plane 착수 준비)
