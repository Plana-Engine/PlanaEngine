# PlanaEngine

**PlanaEngine**은 GTA급 AAA 오픈월드 게임 제작을 최종 목표로 설계된 **AI-First 자체 개발 게임 엔진**입니다.

## Core Pillars
- **AI-First Architecture**: 선언적 텍스트 씬 포맷, Headless-First 결정적 시뮬레이션, 내장 CLI/MCP 제어 평면(`plana::agent`), 자동 시각 회귀 검증(Golden Image Diff)
- **AAA Open-World & Multiplayer Ready**: C++20/23, 실용적 하이브리드 ECS, 잡 시스템, 64-bit 월드 좌표계, 비동기 월드 스트리밍, Headless 전용 서버 겸용 `plana::runtime` / `plana::net`
- **Modern Explicit Graphics & Stack**: Windows 우선 · Vulkan 1.3 단일 백엔드 (얇은 `plana::rhi` 경계 + Slang 셰이더) · SDL3 · vcpkg

## Quick Start (Configure → Build → Test)

- **Windows 원클릭 통합 실행기** (터미널 `cd` 불필요):
  - 루트의 `run_plana.bat` 더블클릭: 대화형 실행기 및 별도 실시간 로그 창 오픈 (마우스 클릭·방향키·숫자키로 3D 화면 열기, 빠른 빌드 후 재실행, 다른 씬 열기, 창 없이 PNG 캡처, 실시간 도형 추가, 자동 테스트까지 한 곳에서 수행)
  - **샌드박스 내 조작법**:
    - `마우스 우클릭 누른 채 이동`: 시점 회전
    - `W / A / S / D`: 전후좌우 이동
    - `Space / Left Ctrl`: 상승 / 하강
    - `Left Shift`: 고속 이동
  - **실시간 수정(Live Hot-Reload) 확인용 데이터 파일** (3D 창이 켜진 채로 저장하면 재시작 없이 즉시 반영):
    - `content/scenes/default_sandbox.scene.json`: 씬 내 오브젝트 위치·크기·색상·회전 속도
    - `content/config/engine_tuning.json`: 카메라 이동 속도, 시뮬레이션 배속, 원점 좌표축 표시 여부

```powershell
# Windows (SDL3 Window + Headless + Tests)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug

# Pure Headless (No SDL3 dependency + Tests)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset headless-debug

# Run Headless CLI for 10 frames with JSON state inspection
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect

# Run Headless Vulkan 1.3 offscreen render & Golden Image SSIM/RMSE verification
.\build\windows-debug\bin\plana.exe --headless --scene cube --frames 10 --width 320 --height 240 --golden tests/golden/rotating_cube_tick10_320x240.png --capture build/capture.png

# Run declarative ECS sandbox scene (.scene.json + Live Tuning + Loopback IPC server)
.\build\windows-debug\bin\plana.exe --window --scene sandbox --agent-port 19777

# Start native Model Context Protocol (MCP) server over stdio for AI coding agents
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
```

## Documentation
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)

## Status
- 현재 단계: **M2 완료** (`plana::world` 무싱글턴 Sparse-Set ECS & `WorldPos64`, C++20 리플렉션·`Uuid`, VFS 및 `.scene.json` / `engine_tuning.json` 무중단 핫리로드, 절차적 도형·`DebugLinePass`·GPU 타임스탬프 쿼리, `plana::agent` 다중 인스턴스 JSON-RPC IPC 및 표준 MCP 브리지 구축 완료 · M3 3D PBR & Async Asset Pipeline 착수 준비)
