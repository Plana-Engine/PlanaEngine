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

| 항목 | 요구 |
| --- | --- |
| OS | Windows x64가 주 개발 환경입니다. Linux는 Headless 빌드(창 없이 시뮬레이션·테스트)가 CI에서 검증되고, 창 빌드(`linux-*`)는 실험 단계입니다. |
| GPU | Vulkan 1.3을 지원하는 GPU와 최신 드라이버가 필요합니다. |
| 레이 트레이싱 | 선택입니다. 레이 쿼리(`VK_KHR_ray_query`)를 지원하는 GPU에서만 실시간 프로브 GI가 켜지고, 없으면 간접광은 IBL만 씁니다. |
| 컴파일러 | C++23 컴파일러가 필요합니다. Windows는 Visual Studio의 MSVC x64 C++ 도구, Linux는 GCC 또는 Clang입니다. |
| 빌드 도구 | CMake 3.25 이상, Ninja, vcpkg(매니페스트 모드)가 필요합니다. Visual Studio에 들어 있는 CMake·Ninja·vcpkg를 그대로 써도 됩니다. |
| Vulkan SDK | 필요 없습니다. Vulkan 헤더·검증 레이어·Slang 셰이더 컴파일러는 vcpkg가 받아 옵니다. |
| Python | 포맷·검사·에셋 스크립트(`scripts/*.py`)에 Python 3이 필요합니다(CI는 3.12). |
| 포맷터 | 코드를 고칠 때만 clang-format 22.1.3이 필요합니다([AGENTS.md](AGENTS.md#formatting-clang-format-2213-enforced-in-ci-and-by-ctest-plana_coding_style_check)). |
| Linux 패키지 | `ninja-build pkg-config curl zip unzip tar libvulkan1 libxcb1-dev libx11-dev libx11-xcb-dev libxrandr-dev libwayland-dev`가 필요하고, GPU 없이 돌릴 때는 `mesa-vulkan-drivers`(Lavapipe 소프트웨어 Vulkan)를 추가합니다. |

## 설치와 실행

1. 저장소를 받습니다: `git clone https://github.com/Plana-Engine/PlanaEngine.git`
2. vcpkg 위치를 알려 줍니다.
   환경 변수 `VCPKG_ROOT`가 있으면 그것을 쓰고, 없으면 Visual Studio 개발자 셸의 내장 vcpkg를 씁니다.
   의존성은 첫 configure 때 vcpkg가 자동으로 빌드합니다(처음 한 번은 오래 걸립니다).
3. 빌드하고 실행합니다.
   - **Windows 실행기**: 루트의 `run_plana.bat`을 더블클릭합니다.
     `[1] 씬 열기`를 고르면 필요할 때 `windows-debug`를 먼저 빌드한 뒤 씬을 DevTools와 함께 엽니다.
   - **Windows 명령줄**: `powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-debug`
     Visual Studio x64 개발자 셸을 스스로 불러오므로 아무 터미널에서나 됩니다.
   - **Linux**: `scripts/build.sh headless-debug`(= `cmake --workflow --preset headless-debug`)
4. 빌드 결과는 `build/<프리셋>/bin/`에 생깁니다(예: `plana.exe`, `plana_tests.exe`).

### CMake 프리셋

| 프리셋 | 용도 |
| --- | --- |
| `windows-debug`, `windows-release` | Windows 창 + DevTools + Headless 전체 빌드 |
| `headless-debug`, `headless-release` | 창(SDL3) 없는 빌드, Windows·Linux 공통 |
| `headless-shipping` | 출시용 게임 실행 파일만(에이전트·DevTools·CLI·테스트 제외) |
| `headless-sanitize-address`, `headless-sanitize-thread` | Linux ASan+UBSan / TSan 검사 빌드 |
| `linux-debug`, `linux-release` | Linux 창 빌드(실험) |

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
