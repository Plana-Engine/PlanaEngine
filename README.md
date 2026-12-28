<img src="docs/branding/plana_icon.svg" width="96" alt="프라나 엔진 아이콘">

# 프라나 엔진

실사와 애니메이션풍을 함께 그리는 Rust 게임 엔진입니다.
이 브랜치에서 C++에서 Rust로 옮기고 있으며, 내려받을 수 있는 버전은 아직 C++입니다.
AAA급 오픈월드 게임을 목표로 만들고 있습니다.

- 사람과 AI가 같은 에디터 명령으로 게임을 만듭니다.
- 씬과 설정은 모두 텍스트 파일입니다.
- 같은 입력이면 항상 같은 결과가 나와 리플레이와 자동 테스트가 됩니다.

## 다운로드

**[Windows용 인스톨러 받기](https://github.com/Plana-Engine/PlanaEngine/releases/latest/download/PlanaEngineSetup.exe)**

실행하면 에디터와 런처가 설치됩니다.
샘플 게임과 업데이트는 런처에서 받습니다.
내 게임은 런처의 '내 게임'이나 에디터의 파일 메뉴에서 만들고, 열고, 패키징합니다.
Rust나 Visual Studio를 따로 설치하지 않아도 됩니다.

## 요구사항

- Windows x64 (Linux는 Headless만 검증)
- Vulkan 1.3 GPU (레이 트레이싱 GPU면 프로브 GI, 아니면 IBL만)

## 소스로 개발하기

```bat
git clone -b claude/rust-engine https://github.com/Plana-Engine/PlanaEngine.git
PlanaEngine\run_plana.bat
```

빌드에 필요한 도구가 없으면 설치하고, 바뀐 코드를 빌드한 뒤 에디터를 엽니다.
다른 명령은 [ARCHITECTURE 4.1](docs/ARCHITECTURE.md#41-명령어-모음)에 있습니다.

## 문서
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)
