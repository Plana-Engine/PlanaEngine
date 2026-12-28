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

1. [rustup](https://rustup.rs)을 설치합니다.
   컴파일러 버전은 `rust-toolchain.toml`에 있고 저절로 설치됩니다.
2. 영상 디코더를 빌드하는 [nasm](https://www.nasm.us)을 설치하고 `PATH`에 넣습니다(Windows: `winget install nasm`, Linux: `apt install nasm`).
3. 셰이더 컴파일러 [Slang 2026.24.2](https://github.com/shader-slang/slang/releases/tag/v2026.24.2)를 받아 압축을 풀고, 그 안의 `bin` 폴더를 `PATH`에 넣습니다.
4. `git clone -b claude/rust-engine https://github.com/Plana-Engine/PlanaEngine.git`
5. `cargo build`를 실행합니다.
   엔진, 게임, 에셋을 굽는 cooker가 한 번에 만들어지고, 다음부터는 바뀐 것만 빌드합니다.
6. `target\debug\plana --game third_person_sample --editor`로 게임을 에디터에서 엽니다.
   `--editor`를 빼면 바로 플레이합니다.
   첫 실행에서는 에셋을 굽느라 몇 초 걸립니다.
   옵션은 `plana --help`에 있습니다.
7. 새 게임은 `target\debug\plana --new-game games\<이름>`으로 시작합니다.

테스트는 `cargo test --workspace`로 돌립니다.

## 문서
- [아키텍처 설계서 (ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [마일스톤 로드맵 (ROADMAP.md)](docs/ROADMAP.md)
- [AI 에이전트 협업 가이드 (AGENTS.md)](AGENTS.md)
