<img src="docs/branding/plana_icon.svg" width="96" alt="프라나 엔진 아이콘">

# PlanaEngine

**프라나 엔진**(PlanaEngine)은 실사 PBR과 **하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 제작을 목표로 설계된 **AI-First 자체 개발 게임 엔진**입니다.

## Core Pillars
- **AI-First Architecture**: 선언적 텍스트 씬 포맷(`.scene.json`), Live Tuning(`.json`), Headless-First 결정적 시뮬레이션, 내장 CLI/MCP 제어 평면(`plana::agent`), 자동 시각 회귀 검증(Golden Image Diff)
- **Open-World & Multiplayer Ready**: C++20, 실용적 하이브리드 ECS, 멀티스레드 잡 시스템, 64-bit 월드 좌표계(`WorldPosition64`), CPU 전용 비동기 에셋 스트리밍(`plana::asset` + Content-Addressed `.passet`), Headless 전용 서버 겸용 `plana::runtime`
- **Modern Explicit Graphics & Tooling**: Windows 우선 · Vulkan 1.3 단일 백엔드(`plana::rhi`: Dynamic Rendering, Sync2, Bindless Free-List, Timeline Deferred Deletion, Compute & `DrawIndexedIndirectCount`) · Slang 셰이더 · GPU-Driven Bindless PBR / Split-Sum IBL / 4-Cascade CSM / Auto-Exposure / ToneMap(기본 `Neutral`, `ACES`/`AgX`/`GT` 등 7종) / `FXAA`·`TAA` / 선택 실루엣 외곽선(`SelectionOutline`) · 경량 런타임 DevTools(`plana::devtools`)

## Quick Start (Configure → Build → Test)

- **Windows 원클릭 통합 실행기** (터미널 `cd` 불필요):
  - 루트의 `run_plana.bat` 더블클릭: 대화형 실행기 및 별도 실시간 로그 창 오픈

### 3D 뷰포트 / 샌드박스 조작법

| 입력 | 동작 |
| --- | --- |
| 마우스 우클릭 누른 채 이동 | 시점 회전 |
| `W` / `A` / `S` / `D` | 전후좌우 이동 |
| 마우스 우클릭 + `E` | 상승 |
| 마우스 우클릭 + `Q` | 하강 |
| `Left Shift` | 고속 이동 |

### 실시간 수정(Live Hot-Reload)

창이나 DevTools가 켜진 상태에서 `content/scenes/*.scene.json`(씬)이나 `content/config/*.json`(Live Tuning), 게임 전용이면 `games/<이름>/content/` 아래 같은 파일을 저장하면 재시작 없이 바로 반영됩니다.

### 빌드 · 실행 명령

빌드·테스트·포맷 명령은 [AGENTS.md의 Quick Commands](AGENTS.md#1-quick-commands-configure--build--test)에, 쿠커·Headless/MCP·녹화·룩데브 등 나머지 실행 명령은 [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음)에 있습니다.

## Documentation
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)
