<img src="docs/branding/plana_icon.svg" width="96" alt="프라나 엔진 아이콘">

# 프라나 엔진

실사와 애니메이션풍을 함께 그리는 C++ 게임 엔진입니다.
AAA급 오픈월드 게임을 목표로 만들고 있습니다.

- 사람과 AI가 같은 에디터 명령으로 게임을 만듭니다.
- 씬과 설정은 모두 텍스트 파일입니다.
- 같은 입력이면 항상 같은 결과가 나와 리플레이와 자동 테스트가 됩니다.

## 다운로드

**[Windows용 인스톨러 받기](https://github.com/Plana-Engine/PlanaEngine/releases/latest/download/PlanaEngineSetup.exe)**

실행하면 에디터와 런처가 설치됩니다.
샘플 게임과 업데이트는 런처에서 받습니다.

## 요구사항

- Windows x64 (Linux는 Headless만 검증)
- Vulkan 1.3 GPU (레이 트레이싱 GPU면 프로브 GI, 아니면 IBL만)

소스로 개발할 때는 더 필요합니다.

- Visual Studio C++ x64 도구(C++23), CMake 3.25+, Ninja, vcpkg
- Python 3 (스크립트용)
- Vulkan SDK는 필요 없음 (vcpkg가 받음)

## 소스로 개발하기

1. `git clone https://github.com/Plana-Engine/PlanaEngine.git`
2. `run_plana.bat` 실행 → 소스가 바뀌었으면 빌드한 뒤 에디터가 바로 열림 (처음 빌드는 vcpkg 의존성 받느라 오래 걸림).
   씬 고르기·테스트·전체 빌드 메뉴는 `run_plana.bat menu`.
3. Visual Studio로 코드를 볼 때는 `open_solution.bat` 실행 → 최신 코드로 솔루션을 만들어 엶 (F5는 Editor 디버깅).

## 문서
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)
