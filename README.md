<img src="docs/branding/plana_icon.svg" width="96" alt="프라나 엔진 아이콘">

# PlanaEngine

**프라나 엔진**(PlanaEngine)은 실사 PBR과 **하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 제작을 목표로 설계된 **AI-First 자체 개발 게임 엔진**입니다.

## Core Pillars
- **AI-First Architecture**: 선언적 텍스트 씬 포맷(`.scene.json`), Live Tuning(`.json`), Headless-First 결정적 시뮬레이션, 내장 CLI/MCP 제어 평면(`plana::agent`), 자동 시각 회귀 검증(Golden Image Diff)
- **Open-World Ready**: 실용적 하이브리드 ECS, 멀티스레드 잡 시스템, 64-bit 월드 좌표계(`WorldPosition64`), CPU 전용 비동기 에셋 스트리밍(`plana::asset` + Content-Addressed `.passet`)
- **Multiplayer Ready**: 고정 틱 시뮬레이션, 이름 있는 입력 액션(`InputFrame`), `Uuid` 엔티티 참조(AGENTS.md 규칙 `multiplayer-ready`), Headless 전용 서버 겸용 `plana::runtime`
- **Modern Explicit Graphics**: Windows 우선 · Vulkan 1.3 단일 백엔드(`plana::rhi`) · Slang 셰이더 · GPU-Driven Bindless PBR
- **Tooling**: 경량 런타임 DevTools(`plana::devtools`)

## 요구사항

- Windows x64 (Linux는 Headless만 검증)
- Vulkan 1.3 GPU (레이 트레이싱 GPU면 프로브 GI, 아니면 IBL만)
- Visual Studio C++ x64 도구(C++23), CMake 3.25+, Ninja, vcpkg
- Python 3 (스크립트용)
- Vulkan SDK는 필요 없음 (vcpkg가 받음)

## 설치와 실행

1. `git clone https://github.com/Plana-Engine/PlanaEngine.git`
2. `run_plana.bat` 실행 → `[1] 씬 열기` (처음엔 자동 빌드, vcpkg 의존성 받느라 오래 걸림)

명령줄 빌드: `scripts/build.ps1 -Preset windows-debug` (Linux: `scripts/build.sh`), 프리셋 목록은 [AGENTS.md](AGENTS.md#1-quick-commands-configure--build--test).

### 단축키

DevTools에서 `F1`(또는 `Help > Shortcuts`)를 누르면 모든 단축키와 현재 게임 입력 바인딩(자유 카메라 포함)이 나옵니다.
키를 실제로 처리하는 표에서 바로 만든 목록이라 항상 지금 키와 같습니다.

### 실시간 수정(Live Hot-Reload)

창이나 DevTools가 켜진 상태에서 `content/scenes/*.scene.json`(씬)이나 `content/config/*.json`(Live Tuning), 게임 전용이면 `games/<이름>/content/` 아래 같은 파일을 저장하면 재시작 없이 바로 반영됩니다.

### 빌드 · 실행 명령

빌드·테스트·포맷 명령은 [AGENTS.md의 Quick Commands](AGENTS.md#1-quick-commands-configure--build--test)에, 쿠커·Headless/MCP·녹화·룩데브 등 나머지 실행 명령은 [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음)에 있습니다.

## Documentation
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)
