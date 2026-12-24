<img src="docs/branding/plana_icon.svg" width="96" alt="프라나 엔진 아이콘">

# PlanaEngine

**프라나 엔진**(PlanaEngine)은 실사 PBR과 **하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 제작을 목표로 설계된 **AI-First 자체 개발 게임 엔진**입니다.

## Core Pillars
- **AI-First Architecture**: 선언적 텍스트 씬 포맷(`.scene.json`), Live Tuning(`.json`), Headless-First 결정적 시뮬레이션, 내장 CLI/MCP 제어 평면(`plana::agent`), 자동 시각 회귀 검증(Golden Image Diff)
- **Open-World Ready**: 실용적 하이브리드 ECS, 멀티스레드 잡 시스템, 64-bit 월드 좌표계(`WorldPosition64`), CPU 전용 비동기 에셋 스트리밍(`plana::asset` + Content-Addressed `.passet`)
- **Multiplayer Ready**: 고정 틱 시뮬레이션, 이름 있는 입력 액션(`InputFrame`), `Uuid` 엔티티 참조(AGENTS.md 규칙 `multiplayer-ready`), Headless 전용 서버 겸용 `plana::runtime`
- **Modern Explicit Graphics**: Windows 우선 · Vulkan 1.3 단일 백엔드(`plana::rhi`) · Slang 셰이더 · GPU-Driven Bindless PBR
- **Tooling**: 런타임 Editor(`plana::editor`)

## 요구사항

- Windows x64 (Linux는 Headless만 검증)
- Vulkan 1.3 GPU (레이 트레이싱 GPU면 프로브 GI, 아니면 IBL만)
- Visual Studio C++ x64 도구(C++23), CMake 3.25+, Ninja, vcpkg
- Python 3 (스크립트용)
- Vulkan SDK는 필요 없음 (vcpkg가 받음)

## 설치와 실행

엔진을 써 보기만 할 사람은 `PlanaEngineSetup.exe`(인스톨러)를 실행하면 됩니다.
에디터와 샘플 게임이 설치되고, 바탕 화면의 런처가 새 버전을 받아 줍니다 (인스톨러 만들기: [ARCHITECTURE.md](docs/ARCHITECTURE.md) 4.1).
아래는 소스로 개발할 때입니다.

1. `git clone https://github.com/Plana-Engine/PlanaEngine.git`
2. `run_plana.bat` 실행 → 소스가 바뀌었으면 빌드한 뒤 에디터가 바로 열림 (처음 빌드는 vcpkg 의존성 받느라 오래 걸림).
   씬 고르기·테스트·전체 빌드 메뉴는 `run_plana.bat menu`.
3. Visual Studio로 코드를 볼 때는 `open_solution.bat` 실행 → 최신 코드로 솔루션을 만들어 엶 (F5는 Editor 디버깅).

## Documentation
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)
