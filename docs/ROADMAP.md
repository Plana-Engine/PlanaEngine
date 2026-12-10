# PlanaEngine Milestone Roadmap

실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 엔진이 최종 목표입니다.
마일스톤마다 엔진 기능을 하나씩 만들고, 마일스톤 묶음 끝의 Stage 샘플 게임에서 그 기능들을 함께 써서 실전 검증합니다(Stage 1 MMD 공연 → Stage 2 샘플 게임 2종 → Stage 3 공포 샘플 → Stage 4 4인 코옵 전투 게임 → Stage 5 오픈월드 게임).
소규모 무대에서 캐릭터·조명·시청각 코어를 먼저 완성하고, 작은 레벨에서 멀티플레이와 전투를 검증한 뒤 대규모 심리스 오픈월드로 넓히며, 매 마일스톤마다 실행 가능하고 AI가 자동 검증할 수 있는 결과물을 남깁니다.

---

## 로드맵 한눈에 보기

```mermaid
flowchart TB
    subgraph Done["완료: 엔진 코어 · 캐릭터 · 무대"]
        direction LR
        M0["M0~M8<br/>코어·렌더·물리·애니메이션<br/>Toon·오디오·타임라인"] --> S1(["Stage 1<br/>MMD 공연"])
    end
    subgraph Stage2["게임플레이 기반"]
        direction LR
        M9["M9<br/>Play-time Development"] --> M10["M10<br/>Locomotion"] --> M11["M11<br/>Particles"] --> M12["M12<br/>Prefabs"] --> S2(["Stage 2<br/>샘플 게임 2종"])
    end
    subgraph Stage3["게임 루프 기반"]
        direction LR
        M13["M13<br/>Interaction & Game Flow"] --> M14["M14<br/>Game Audio"] --> M15["M15<br/>NPC AI"] & M16["M16<br/>Runtime UI"]
        M15 & M16 --> M17["M17<br/>Save System"] --> M18["M18<br/>Post Process"] --> M19["M19<br/>AI Playtest"] --> M20["M20<br/>Packaging"] --> S3(["Stage 3<br/>공포 샘플"])
    end
    subgraph Tools["편집 도구"]
        direction LR
        M21["M21<br/>Editor Commands, Undo & Fast Restart"] --> M22["M22<br/>Editor"]
    end
    subgraph Stage4["멀티플레이·전투"]
        direction LR
        M23["M23<br/>Multiplayer"] --> M24["M24<br/>Combat"] --> S4(["Stage 4<br/>4인 코옵 전투 게임"])
    end
    subgraph Stage5["오픈월드"]
        direction LR
        M25["M25<br/>Vehicles"] --> M26["M26<br/>Streaming"] --> M27["M27<br/>Atmosphere & Time of Day"] --> M28["M28<br/>Living Open World"] --> S5(["Stage 5<br/>오픈월드 게임"])
    end
    Done --> Stage2 --> Stage3 --> Tools --> Stage4 --> Stage5

    classDef done fill:#d9f2e3,stroke:#2e8b57,color:#1b4d33
    classDef stage fill:#fff1c9,stroke:#c99a06,color:#5c4500,font-weight:bold
    class M0,M11,M12,S1,S2 done
    class S3,S4,S5 stage
```

- **마일스톤은 엔진 기능 하나 (확정)**: 마일스톤 하나는 엔진 기능 하나이고, 그 기능의 범위·완료 조건·후보를 모두 그 마일스톤 절에만 적습니다.
  번호는 만드는 순서이고, 서로 기다리지 않는 마일스톤은 동시에 진행합니다(M15와 M16).
  같은 기능을 나중에 크게 넓히는 일은 그때의 새 마일스톤으로 둡니다(Runtime UI는 M16, DevTools를 그 UI로 옮기는 일은 M22).
- **Stage 게임은 엔진 검증 샘플 (확정)**: Stage 게임은 앞선 마일스톤을 함께 써 보는 샘플이고, 게임 자체의 분량과 완성도는 목표가 아닙니다.
  Stage 절에는 샘플의 구성, 마일스톤을 쓰는 순서, 검증 항목만 적고, 레벨·퍼즐·분량 같은 콘텐츠 작업은 마일스톤에 적지 않습니다.
  마일스톤 완료 조건은 그 묶음의 Stage 샘플에서 기능이 동작하고 자동 테스트가 CI에서 통과하는 것입니다.
  장르 중립 기능만 엔진에 넣고 타이틀 규칙은 게임에 두며, 엔진 기능은 다음 Stage에서의 두 번째 쓰임새가 있어야 합니다(AGENTS.md 규칙 `tuning-not-constants`).
- **주 작업 방식은 플레이하며 개발하기**: 프라나 엔진의 주 작업 방식은 게임을 플레이하다가 DevTools에 늘 떠 있는 AI 채팅 창에서 AI와 대화하며 그 자리에서 게임을 고치는 것입니다.
  이 방식을 M9에서 먼저 만들었고, 편집·재시작 기능(M21 Fast Restart, M22 통일 편집 모델)은 이 대화 흐름에 붙는 것을 기준으로 설계합니다.
- **AI가 할 수 있는 것은 사람도 할 수 있음 (확정)**: 모든 엔진 명령(월드 편집, 데이터 파일 값, 실행 제어, 확인 도구)은 등록된 명령 하나이고 DevTools UI와 AI(MCP)는 그 명령을 부르는 두 입구입니다.
  C++·새 시스템 작성은 AI 몫입니다.
  에디터 명령 층(M21)과 기본 사람 편집 UI(M22)는 Stage 3 뒤에 넣고, Stage 3 샘플 레벨은 씬 생성 스크립트와 AI 채팅으로 배치합니다.
  설계는 ARCHITECTURE 3.6 "DevTools 통합 경계 & Scope Cap".
- **Stage 종료 시 재계획**: 각 Stage가 끝나면 그 결과(엔진 결함·누락 목록, 제작 속도, 성능 실측)로 다음 묶음 마일스톤의 범위와 순서를 다시 계획합니다.
  데디케이티드 서버는 마일스톤 밖 후보로 둡니다.
- **표시**: 파일 형식·ID 규칙·컴포넌트 구조·씬 스키마와 사용자가 정한 방향만 **(확정)**입니다.
  나머지 항목과 M21 이후 마일스톤 전체는 착수 때 다시 보는 초안입니다.
  **완료 조건 밖 후보**는 그 기능에 속하지만 마일스톤 완료에 필요하지 않은 항목이고, 적힌 필요가 생길 때 넣습니다.

---

## 공통 성능 게이트 기준 (Performance Gate Baseline)
- **측정 기준 하드웨어**: 현재 개발 PC(NVIDIA GeForce RTX 5080 · Intel Core i7-14700KF), Release 빌드(`windows-release`), 1920×1080 Headless 오프스크린 렌더, `scripts/benchmark.ps1`.
- **최소 사양 목표**: **RTX 4060급 GPU에서 1080p 60 FPS**.
  실기기 대신 기준 PC에서 예산을 줄여 근사하며(RTX 5080 ≈ RTX 4060의 약 2.5~3배 래스터 성능), 실기기 검증은 M20 배포 패키지(Stage 2·3 샘플)에서 1회 수행하고, 코옵 전투 게임은 Stage 4, 오픈월드 규모는 Stage 5에서 다시 확인합니다.
- **각 마일스톤 완료 조건의 "1080p 60 FPS"는 다음 두 게이트를 모두 통과해야 합니다**:
  1. **최소 사양 근사 GPU 예산**: 프레임 전체를 감싸는 GPU 타임스탬프(`renderer.last_frame_stats.gpu_frame_time_ms`)가 **6.0ms 이하**(`-MaxGpuFrameMs`, 기본 6.0)
  2. **기준 PC 실시간 하한**: 평균 프레임 벽시계 시간(`stats.avg_frame_time_ms`, CPU 시뮬레이션 + 렌더 제출 + 대기 포함) 기준 **60 FPS 이상**(`-TargetMinFps`)
- **워밍업 제외**: 벤치마크는 `--frames 180 --warmup-frames 30`으로 실행합니다.
  앞 30프레임(셰이더 컴파일·파이프라인 생성·첫 업로드 등 시작 비용, 첫 프레임 약 150ms)은 정상 실행되지만 벽시계·CPU 스테이지 집계(`total`/`avg`/`max`)에서 제외되며(`RuntimeConfig::TimingWarmupFrames`, `stats.timed_frames`), 평균이 측정 프레임 수에 따라 흔들리지 않습니다.
  플레이 중 파이프라인 컴파일 히치는 이 게이트가 아닌 M7 셰이더 `Hot Reload`·M26 스트리밍 히치 검증에서 다룹니다.
- **벤치마크는 `--no-hot-reload`로 실행**: Headless는 기본으로 매 프레임 감시 파일 전체를 읽어 해시하므로(즉시 재로드에 기대는 테스트용) Input 스테이지 비용이 커집니다.
  벤치마크 스크립트는 감시를 끄고, 폴링 간격은 `RuntimeConfig::HotReloadPollIntervalMs`로 바꿀 수 있습니다.
  CPU 전용 예산 게이트는 CPU 부하가 커지는 M14(공간 음향)·M16(UI)·M28(군중·교통) 시점에 도입합니다.
- CI(GitHub Actions)·Lavapipe 환경은 성능 게이트가 아닌 기능·시각 회귀(Golden Image Diff)만 판정하며, Catch2 하드웨어 GPU 예산 테스트(예: `TestCharacterRender`)는 16.67ms 하한만 확인합니다.
- 기준 하드웨어나 최소 사양 목표가 바뀌면 이 절과 스크립트 기본값을 함께 갱신하고, 이전 마일스톤 벤치마크를 다시 측정합니다.

---

## 완료된 마일스톤 (M0~M8, Stage 1)
아래는 완료 기록의 요약입니다.
각 모듈의 경계와 원칙은 [ARCHITECTURE.md](ARCHITECTURE.md)의 해당 모듈 절, 현재 동작은 코드가 기준이고, 자세한 경과는 git 기록에 있습니다.

### M0: Foundation & AI-First Harness (완료)
- C++20 + CMake/Ninja + vcpkg 매니페스트 빌드, `plana::core`(로거·어설션·할당자·`WorldPosition64` 수학·잡 시스템), SDL3 `plana::platform`과 `PLANA_HEADLESS_ONLY`, 최소 `Runtime` 루프와 Headless 실행 `plana`, `AGENTS.md`와 GitHub Actions CI.

### M1: Vulkan 1.3 Backend & Automated Visual Verification (완료)
- 얇은 `plana::rhi` 위 Vulkan 1.3(Dynamic Rendering·Sync2·Bindless·VMA, vcpkg로 SDK 없이 재현), Slang → SPIR-V, Render Graph v1, Headless 오프스크린 렌더 + 골든 이미지 비교(SSIM/RMSE), Validation Layers 에러 0건.

### M2: Declarative World, ECS & Agent Control Plane (완료)
- 인스턴스 소유 ECS와 리플렉션, 결정적 고정 틱, `.scene.json`, `RenderSync` 추출, JSON-RPC 에이전트 서버 + MCP 브리지, 씬·`Tuning` JSON `Hot Reload`.
  AI가 MCP만으로 배치 → 캡처 → 검증하는 E2E 통과.

### M3: 3D PBR Renderer & Async Asset Pipeline (완료)
- `plana::asset` 비동기 로더와 오프라인 `tools/cooker`(glTF → `.passet`), Bindless PBR 머티리얼, IBL, 4-CSM, 톤 매핑·자동 노출·FXAA/TAA, GPU 컬링 + Indirect Draw, 지연 삭제 큐, Tracy, DevTools 도킹 뷰포트·Inspector.

### M4: Physics & Character Sandbox (완료)
- Jolt(`JPH_DOUBLE_PRECISION`, 잡 시스템 공유), 캐릭터 컨트롤러(`CharacterVirtual`), 3인칭 카메라 리그, 선언적 입력 액션 맵, `IGameModule` 경계.
  같은 빌드에서 멀티스레드 1,000프레임 결정성 오차 0.

### M5: Humanoid Character & Advanced Animation (완료)
- VRM 1.0 호환 55본 표준 휴머노이드와 VRM/glTF 자동 매핑, 리타게팅, 2D BlendSpace·애니메이션 그래프·레이어 블렌딩·루트 모션, Foot/Look-At/Hand IK, Jolt 래그돌, 모프 타깃 표정, 반투명 패스, 모듈형 파츠, 스키닝 LOD.

### M6: Subculture Character Rendering & Secondary Physics (완료)
- Toon 셰이딩(파츠 역할, 얼굴 SDF, 다층 Ramp, 헤어 이방성, 눈, 앞머리 투과, 외곽선), 깊이/스텐실 프리패스, SpringBone 2차 물리, DoF·Bloom·색보정·LUT, 씬별 룩 프로필.

### M7: Engine Prep & Stage Lighting (완료)
- `Runtime` 내부 분리, 충돌 → 래그돌 판정을 게임 시스템으로 이전, 에이전트 IPC 토큰 인증과 VFS 경로 제한, Slang 셰이더 `Hot Reload`, 클러스터드 포워드 다중 광원, 스포트 그림자 아틀라스, 프록셀 볼류메트릭 안개.

### M8: Music & Motion Timeline (완료)
- `plana::audio`(miniaudio, `.paudio` Opus, 샘플 단위 오디오 클럭, 사운드 카드 링이 틱 속도를 정함), MMD 파이프라인(VMD 쿠킹, MMD IK·부여 본, MMD 강체 → SpringBone 근사), 오디오 클럭에 묶인 범용 타임라인(`timeline_*` RPC), 안정된 프록셀 안개.
- **결정**: 무대 빔 기본값은 해석적 빔 + 그림자 탭(`BeamMethod` `Analytic`, 최대 8개)이고 `Raymarch`는 화질 기준선으로만 남깁니다.
  해석적 빔은 균일·높이 안개 전제라 3D 밀도 볼륨(연기 기계)을 넣으면 다시 검토하고, 태양 갓레이 전용 패스는 필요해질 때 넣습니다.

### Stage 1: MMD 공연 (완료, 로컬 전용)
- 로컬 전용 PMX 모델 2종으로 낮(2분 40초)·밤(3분 35초) 공연을 음악·모션·카메라가 동기된 채 끝까지 재생했습니다.
  모델·모션·음원과 파생물은 AGENTS.md 규칙 `local-only-content`의 무시 경로에만 둡니다.
- 과정에서 화면 공간 AO(GTAO)와 태양 접촉 그림자를 넣었고, SpringBone 떨림·치마 관통을 줄였습니다.
- **이후 마일스톤 반영 후보**: 캐릭터 키에 맞춘 VMD 카메라 크기 보정(M22), MMD 스피어·툰 텍스처 변환과 모델마다 손으로 정하는 SpringBone 변환 옵션 줄이기(에셋 파이프라인).

---

## M9: Play-time Development
**목표**: 게임을 플레이하다가 멈추지 않고 그 자리에서 고치며 개발합니다.
중심은 DevTools를 열면 바로 AI와 연결되어 떠 있는 AI 채팅 창이고, AI가 실행 중인 게임을 보고 고치며(월드 편집·튜닝·캡처), 필요하면 C++ 코드를 고쳐 다시 빌드한 뒤 같은 대화로 이어서 작업합니다.
사람이 코드를 직접 고치지 않는다는 전제(ARCHITECTURE 1장)를 사용자 화면까지 끌어오며, Stage 2 샘플을 이 방식으로 만들며 다듬습니다.

- **AI 채팅 (확정)**
  - **에이전트 중립 (ACP)**: 엔진은 LLM을 직접 부르지 않고 사용자의 로컬 AI 코딩 에이전트(Claude Code, Codex, Gemini CLI, `ai_chat/agents.json`에 더한 ACP 에이전트)를 자식 프로세스로 띄워 Agent Client Protocol로 대화합니다.
    인증은 각 에이전트의 사용자 로그인이고 엔진은 API 키를 다루지 않습니다.
    에이전트는 엔진 MCP 브리지로 실행 중인 게임을 조작하고, 자기 도구로 코드를 고칩니다.
  - **권한과 저장**: 에이전트가 묻는 동작은 채팅의 선택지 버튼으로 묻고, 세션 모드는 Claude Code의 Auto(권한 판단을 Claude가 맡음)를, 없으면 파일 수정을 묻지 않는 모드를 고릅니다.
    씬 저장은 지금 규칙대로 사람의 `Ctrl+S`·"저장해" 요청으로만 합니다.
  - **재빌드 후 재시작**: AI가 C++를 고치고 `engine_rebuild_restart`를 부르면 응답이 끝난 뒤 엔진이 종료되고, 스크립트가 증분 빌드 후 같은 씬·같은 대화로 다시 띄웁니다(실패하면 이전 실행 파일로 돌아와 빌드 오류를 대화에 넣음).
    Fast Restart(M21) 전까지 씬은 파일 상태로 다시 시작합니다.
- **진행**: AI 채팅의 채팅·승인·재빌드 후 재시작을 만들었고 가짜 ACP 에이전트로 CI에서 검증합니다.
  사용자 PC에서 실행기로 연 DevTools의 AI 채팅이 Claude Code와 연결되어 답하는 것을 확인했고, 승인 버튼과 실제 재빌드 후 재시작은 Stage 2 샘플 작업에 쓰며 다듬습니다.
  완료 조건 중 "둘 이상의 에이전트 비교"는 아직 하지 않았습니다(2026-12-10 기준 연결을 확인한 것은 Claude Code뿐이고, Codex·Gemini CLI로 같은 작업을 해 본 기록이 없음).
  설계는 ARCHITECTURE 3.6 "DevTools AI 채팅".
- **플레이 중 고치기 도구 (완료)**: 플레이 중 고치기를 돕는 장치는 이 마일스톤에 넣습니다.
  - **엔진 로그 읽기**: AI가 `log_read`로 최근 경고·오류를 읽고, 채팅은 메시지마다 새 오류·경고 수를 알려 줍니다.
  - **AI 답변 하나 되돌리기**: 채팅 창 `Undo` 버튼이 마지막 답변의 월드 편집(엔티티·튜닝·재질)과 코드 파일 변경을 되돌립니다.
    시뮬레이션 진행은 남기고, C++를 되돌리면 재빌드 후 재시작합니다.
  - **느리게·빨리 감기**: DevTools `Ctrl+-`·`Ctrl+=`(0.1~4배)과 AI의 `sim_set_speed`.
  - **입력 기록과 재생**: 엔진은 씬이 시작된 뒤의 틱별 입력을 늘 기억합니다.
    사람이 채팅에 "방금 이상했어"라고 쓰면 AI가 `replay_save`로 파일에 남기고 `replay_play`로 같은 장면을 다시 돌려 보며, 끝 상태가 기록과 같은지 알려 줍니다.
    같은 파일을 회귀 테스트와 입력 대본으로도 씁니다.
  - **Visualization mode**: 언리얼 뷰포트 뷰 모드처럼 라이팅만·와이어프레임·LOD·라이트 복잡도 등 22개 모드를 사람(DevTools `View` 메뉴·`Alt`+숫자)과 AI(`render_capture`의 `visualization_mode`)가 함께 씁니다.
    오버드로·셰이더 복잡도·밉/텍셀 밀도·트리거 볼륨 표시는 후보입니다.
    설계는 ARCHITECTURE 3.2 "Visualization mode".
  - **오프라인 영상 출력**: `plana --write-movie <DIR>`가 결정적 클럭으로 프레임마다 PNG와 정확히 맞는 소리(`audio.wav`)를 저장하고 `scripts/encode_movie.py`가 MP4로 묶습니다(Godot Movie Maker 방식).
    화면 녹화와 달리 프레임이 빠지지 않고 GPU 없는 CI에서도 확인 영상을 만듭니다.
    설계는 ARCHITECTURE 3.6 "오프라인 영상 출력".
  - **AI 직접 플레이 경로**: 게임 규칙 상태 보기(`IGameModule::Inspect()`), `sim_step`의 액션 이름 입력과 `observe`.
    설계는 ARCHITECTURE 3.6 "AI 직접 플레이 경로".
  - 설계는 ARCHITECTURE 3.6 "DevTools AI 채팅".
    더 필요한 장치는 실사용 점검에서 정합니다.
- **완료 조건 밖 후보: 엔진 내장 실시간 녹화 (`plana::agent`, `plana::render`, `plana::audio`)**: 지금은 `scripts/record_realtime.ps1`이 ffmpeg 화면 캡처 + WASAPI 루프백으로 녹화하고 엔진 끊김과 녹화기 드롭을 구분합니다(Windows 전용, 외부 ffmpeg 필요).
  원격 확인 요청이 계속 잦으면 엔진이 스왑체인과 믹서 출력을 직접 인코딩하는 `record.start`/`record.stop` 명령으로 옮깁니다.
- **완료 조건 (Exit Criteria)**
  - 창 모드 DevTools를 열면 AI 채팅 창이 에이전트와 연결된 채 보이고, 입력 → AI 답이 흘러나오며 표시되고, AI가 MCP 도구로 바꾼 값이 다음 프레임 화면에 반영됨(사용자 손 확인 + 녹화 클립)
  - 실제 에이전트 대신 정해진 응답을 내는 가짜 ACP 에이전트로 채팅의 메시지 해석·도구 호출 표시·중지·권한 질문·이어 하기를 검사하는 Headless 회귀 테스트 통과(CI에는 AI 로그인 불필요)
  - 재빌드 후 재시작: 성공하면 같은 씬·같은 대화로 돌아오고, 실패하면 이전 exe로 돌아와 빌드 오류가 대화에 들어가는 흐름을 가짜 빌드 명령으로 검사하는 회귀 테스트 통과
  - 고른 에이전트가 설치되지 않았거나 로그인하지 않았으면 채팅 패널에 설치·로그인 안내가 뜨고 게임은 그대로 동작
  - Claude Code·Codex·Gemini CLI 중 둘 이상으로 같은 작업(MCP로 값 바꾸기, C++ 수정 후 재빌드)을 해 보고 차이를 기록(사용자 손 확인)

---

## M10: Locomotion Animation
**목표**: 표준 마네킹의 이동 애니메이션을 AAA 게임 수준(실제 모션 캡처, 끊김 없는 전환, 발 미끄러짐 없음, 입력에 맞춘 모션 매칭)으로 올립니다.
경계는 ARCHITECTURE의 `plana::anim`과 "표준 휴머노이드"에 있습니다.

- **데이터 (확정)**: 저장소에는 재배포 가능한 모션 캡처만 넣습니다(100STYLE CC BY 4.0, Quaternius UAL CC0, O3DE MotionMatching Gem 샘플 Apache-2.0 OR MIT).
  LaFAN1·Bandai Namco·Mixamo처럼 비상업·재배포 금지 데이터는 쓰지 않습니다.
- **1단계 클립 데이터**: 대기·좌우·뒤로·뒤로 돌기는 100STYLE 캡처(`scripts/retarget_humanoid_clips.py`), 앞으로 걷기·달리기는 실제 사람의 보행 수치로 만든 클립(`scripts/author_gait_clips.py`), 점프는 핵심 자세 클립(`scripts/author_jump_clips.py`)이고, 기본 속도는 걷기 1.6 m/s, 질주 4.0 m/s입니다.
  클립별 출처는 `scripts/humanoid_clip_sources.json`과 `content/models/mpfb2_human/LICENSE.txt`.
- **2단계 보정**: 관성화 전환, 발 고정, 가속 기울기, 보폭 워핑, 착지 완충.
- **3단계 모션 매칭**: 애니메이션 그래프 `motion_matching` 프로필(100STYLE 원본 테이크와 좌우 반전 사본, 속도 변형)으로 궤적 예측 + 특징 탐색 재생.
  `motion_matching_o3de` 프로필은 O3DE 샘플 17개 테이크와 반전 사본을 쓰고, 캐릭터 튜닝 `motion_matching_o3de` 프로필(걷기 1.25 m/s, 질주 2.2 m/s, 몸을 먼저 돌린 뒤 가속)과 함께 씁니다.
- **플레이어 기본 방식 (확정)**: 블렌드 공간(`default` 프로필)이고, 모션 매칭(`motion_matching` 프로필)은 실험용으로 둡니다.
- **하이브리드 `hybrid_o3de` 프로필**: 예측 경로가 꾸준한 걸음(출발·정지·회전 없음)을 이어 가는 동안은 블렌드 공간이, 출발·정지·회전은 O3DE 모션 매칭이 재생하고, 바뀔 때마다 관성화로 넘어갑니다(`motion_matching.steady_gait_*`).
  기본 방식으로 바꿀지는 비교 영상을 보고 정합니다.
- **완료 조건 밖 후보: 소울라이크 락온 이동을 모션 매칭으로**: 평지 이동 다음 단계입니다.
  모션 매칭이 이동 방향과 따로 바라볼 방향을 받고, 락온 카메라와 대상 고르기(게임플레이)를 더하고, 달리기 속도의 옆걸음·뒷걸음 모션 캡처를 확보합니다(직접 촬영이나 다른 출처, 지금은 걷기 속도의 `StrafeLeft`·`StrafeRight`·`WalkBack`과 O3DE 걷기 구간뿐).
- **완료 기준**: 세 단계가 CI 테스트(발 미끄러짐, 결정성)를 통과합니다.

---

## M11: Particle System (완료)
**목표**: 현대적 파티클 시스템을 갖춥니다.
이펙트 파일 형식, GPU 시뮬레이션·정렬, 텍스처·조명·반투명 정렬·안개를 갖춰 게임과 샘플이 이펙트를 쓰고, 이펙트가 쌓여도 형식을 바꾸지 않습니다.
구조는 ARCHITECTURE의 "파티클"에, 다른 엔진 조사는 [docs/research/PARTICLE_SYSTEM_SURVEY.md](research/PARTICLE_SYSTEM_SURVEY.md)에 있습니다.

- **이펙트 파일 (확정)**: 이펙트는 콘텐츠 루트 `particles/` 폴더의 `.particle.json` 파일입니다.
  이름 붙은 이미터 여러 개, 이미터마다 `spawn`/`init`/`update`/`render` 단계와 `"type"`이 붙은 모듈 목록, 값 표기 4종(상수·`random`·`over_life`·`gradient`), 이름 붙은 파라미터(`{"parameter": 이름}`)로 이루어집니다.
  노드 그래프와 식 언어는 두지 않습니다.
- **구조 (확정)**: 엔티티에는 `ParticleEffect` 컴포넌트(`effect_path`)를 붙이고, 게임 코드는 요청 `ParticleBurstRequest`(엔티티)와 `ParticlePlayRequest`(파일 경로, 위치, 방향, 파라미터)를 보냅니다.
  파티클 하나하나는 엔티티가 아니라 `particles::ParticleSimulation`에 두며, 화면 표시 전용이라 시뮬레이션 상태·네트워크 동기화 대상이 아닙니다.
- **시뮬레이션 (확정)**: GPU 시뮬레이션이 기본입니다.
  방출 개수·버스트만 CPU에서 정하고, 파티클 하나하나는 GPU 컴퓨트에서 진행·정렬합니다.
  파티클은 결정적일 필요가 없습니다.
- **완료**: 이펙트 파일과 `ParticleEffect`·`Play`, 연속 방출·버스트·재생 시간, 수명 곡선(크기·색), 중력·감쇠, 조명 받는(`Lit`) 파티클과 발광(가산) 파티클, 소프트 파티클, 파일 핫 리로드, 일인칭 샘플 적용(총구 화염·충돌 파편), GPU 시뮬레이션과 GPU 정렬(게임 시간으로 렌더 프레임마다 진행, 일시정지·재생 속도를 따름), 텍스처·플립북·회전·속도 방향 늘이기 스프라이트와 생성 텍스처, 해 그림자와 클러스터 광원을 받는 파티클, 빠른 파티클의 TAA 번짐 방지, 반투명 메시와 이미터 단위로 섞어 정렬(`sort_priority`), 반투명 메시와 파티클의 볼류메트릭 안개, 측정용 씬 `particle_benchmark`(파티클 약 9만 개), 샘플 이펙트 16종 쇼케이스 씬 `particle_showcase`(물·불·금속·나무·흙, 모닥불·용접 불꽃·마법 오라·유리 뒤 증기·먼지, 연기·폭발·피·빛 리본·폭죽·메시 파편, `content/particles/showcase/`, `scripts/generate_particle_showcase.py`), 일정 간격 반복 버스트(`burst_interval_sec`), 리본·트레일 렌더러(`render.type` `Ribbon`, 쇼케이스 `light_ribbons`), 메시 파티클(`render.type` `Mesh`, 장면 메시와 같은 컬링·그림자·조명·속도 버퍼, 쇼케이스 `mesh_debris`), 장면 깊이 버퍼 충돌(`DepthCollision`: 튕김·마찰·수명 감소).
- **완료 조건 밖 후보**: 화면 밖에서도 되는 충돌(거리장·물리 형상), 이벤트·서브 이미터, 빛을 내는 파티클, 왜곡, 거리별 LOD.
- 날씨 파티클과 데칼은 M28에 남깁니다.

---

## M12: Prefabs (`plana::world`, `plana::runtime`, `plana::agent`) (완료)
**목표**: 게임이 실행 중에 만드는 물체(총알·캐릭터·총기)를 C++ 코드에 값을 적어 만들지 않고, **`.prefab.json` 프리팹을 `Commands.SpawnPrefab` 하나로 띄우는 방식**으로 만듭니다.
씬 로드·게임 스폰·에이전트 스폰(이후 M26 셀 스트리밍)이 같은 스폰 경로를 쓰고, Stage 2 샘플의 총알·캐릭터·총기를 프리팹으로 바꿔 검증합니다.
개발은 플레이하며 하므로(M9), 프리팹 만들기·고치기도 게임을 멈추지 않고 합니다.

- **설계 결정 (확정)**: 아래는 코드 전에 정한 규칙입니다.
  - **파일 형식**: `.prefab.json`은 씬 파일과 같은 형식(이름·`uuid`·컴포넌트를 가진 엔티티 목록)이고, 컴포넌트 검사는 씬·에이전트와 같은 코드(`World::ValidateEntityComponentsJson`)입니다.
    파일은 콘텐츠 루트 `prefabs/` 폴더에 두고(`engine://prefabs/`, `game://prefabs/`), 읽기와 검사는 `world::ReadPrefabFile`(`plana/world/Prefab.h`) 하나입니다.
    씬 파일·에이전트는 프리팹을 경로 문자열로 가리키고, 형식이 틀리거나 없는 경로는 로드 때 경로와 이유를 담은 오류가 됩니다.
    게임 C++ 코드는 빌드가 `prefabs/` 폴더에서 만드는 `plana/games/<game>/Prefabs.h`의 이름(`prefabs::ProjectileBall()`)으로만 가리켜 틀린 이름은 컴파일 오류이고, `games/*`에 경로 문자열을 쓰면 `cmake/CheckArchitecture.cmake`가 막습니다.
    커밋된 프리팹은 CTest가 모두 검사합니다.
  - **중첩 없음으로 시작**: 프리팹 안에 다른 프리팹 인스턴스를 넣지 않습니다(캐릭터와 총은 한 프리팹).
    중첩은 위 UUID 규칙을 반복해 나중에 붙이며 파일 형식은 바뀌지 않습니다.
  - **씬에 적는 형식**: 인스턴스 루트는 씬의 평범한 엔티티 항목이고 `Prefab` 컴포넌트(프리팹 경로)와 `Transform`만 가집니다.
    하위 엔티티는 씬 파일에 쓰지 않습니다.
    씬의 다른 엔티티는 인스턴스 루트만 가리킬 수 있고(씬 검사가 막음), 인스턴스 안 엔티티는 가리키지 않습니다.
  - **AI 규칙 하나**: 게임이 실행 중 만드는 것은 모두 프리팹이고, 한 번만 쓰는 고정 배치물만 씬에 직접 적습니다.
    `games/*`의 `GameWorld`에는 엔티티를 직접 만드는 함수가 없고 `Commands.SpawnPrefab`만 쓸 수 있으며, 컴파일러가 막습니다.
  - **`Commands.SpawnPrefab`**: 위치·회전·부모와 루트 컴포넌트 초기값(총알 속도·발사자·수명처럼 그 순간 정해지는 값, 저장되지 않음)을 담습니다.
    넣는 순간 루트 `EntityRef`를 바로 돌려받으며, 루트 UUID는 실행 중 생성 시드 수열에서 나오므로 리플레이에서도 같습니다.
    게임 시스템 뒤, 물리 앞의 동기화 지점에서 반영되어 넣은 틱에 들어오고 그 틱 물리부터 참여합니다.
  - **삭제**: 실행 중에는 인스턴스 안 아무 엔티티나 지울 수 있고, 루트를 지우면 하위 전체가 지워집니다.
    편집 저장에서 부품 삭제는 프리팹 원본을 고치는 것으로만 남습니다.
  - **핫리로드**: 원본이 바뀌면 씬에 놓인 것과 실행 중 스폰된 것을 포함한 모든 살아 있는 인스턴스에 바뀐 필드만 덮어써 런타임 상태(속도·애니메이션 진행 등)를 지킵니다.
    생기거나 빠진 컴포넌트만 추가·제거하고, 인스턴스를 다시 만들지 않습니다.
  - **리플레이**: 리플레이 파일에 쓰인 프리팹의 해시를 기록하고, 재생 때 다르면 경고합니다.
  - **프리팹으로 저장**: 고른 엔티티는 그 자리에서 새 프리팹의 인스턴스가 됩니다(자식 UUID가 Hash 규칙으로 바뀌므로 저장 전에 바뀌는 참조 개수를 보여 줌).
  - **원본 고치기**: 따로 여는 편집 화면 없이, 아무 인스턴스나 고치고 저장하면 원본에 반영됩니다(아래 "인스턴스 안 수정은 원본에 저장").
  - **되돌리기**: `AgentUndoJournal`이 프리팹 생성·수정·스폰과 그 파일 쓰기를 함께 되돌립니다.
  - **기존 샘플 이전**: 프리팹 파일은 한 번 만든 뒤 저장소 파일이 원본입니다.
    씬 생성 스크립트(`build_*_scene.py`)는 그 부분을 만들지 않고 `Prefab` 루트만 씁니다.
    씬 형식은 그대로라 `scripts/migrate_scenes.py` 단계는 없습니다.
  - **전부 아니면 전무**: 스폰은 파일 읽기와 검사(위 형식, 컴포넌트 이름·필드, 루트 하나, 부모와 엔티티 링크가 프리팹 안, 루트 전용 컴포넌트는 루트에만)를 먼저 끝내고, 하나라도 틀리면 엔티티를 하나도 만들지 않습니다.
- **프리팹은 복사 템플릿 (확정)**: 스폰된 엔티티는 일반 엔티티이고, 실행 중에는 템플릿을 참조하지 않습니다.
  인스턴스 루트에만 프리팹 경로 표시가 붙으며 저장과 핫리로드에만 씁니다(ECS 아키타입이나 상속이 아님).
- **스폰은 `Commands` 버퍼 (확정)**: 게임·에이전트는 `Commands.SpawnPrefab`을 넣고, 게임 시스템 뒤·물리 앞의 동기화 지점(`World::ApplyCommands`)이 반영합니다(ARCHITECTURE 3.3 "엔티티 생명주기").
  프리팹 하나는 한 틱에 통째로 월드에 들어갑니다.
- **스폰 경로는 하나 (확정)**: 씬 로드, 게임 스폰, 에이전트 `prefab_spawn`, M26 셀 스트리밍이 같은 스폰 경로를 씁니다.
- **(확정) 인스턴스 오버라이드 없이 시작합니다**(근거는 [PREFAB_SCENE_FORMAT_COMPARISON.md](research/PREFAB_SCENE_FORMAT_COMPARISON.md)): 씬의 인스턴스는 프리팹 경로와 루트 `Transform`(위치·회전·스케일)과 `ChildOf`(부모, 있으면)만 인스턴스 자체 데이터로 가지며, 다르게 만들려면 프리팹을 하나 더 만듭니다.
  - **(확정) 인스턴스 안 엔티티 UUID는 결정적**: `Hash(인스턴스 루트 Uuid, 프리팹 안 로컬 Uuid)`로 만들고(중첩 프리팹은 단계마다 같은 규칙 반복), 프리팹 내부 참조(`ChildOf.parent`, 엔티티 참조 필드)도 같은 규칙으로 바꿉니다.
    프리팹 파일의 로컬 Uuid는 에이전트·DevTools가 다시 만들지 않습니다.
    재로드해도 UUID가 같아야 `render_capture`·에이전트 명령이 인스턴스 안 엔티티를 안정적으로 가리키고, 나중에 오버라이드를 추가해도 기존 씬 형식을 바꾸지 않아도 됩니다.
  - **인스턴스 오버라이드는 필요해질 때 추가**: 필드 값 덮어쓰기(`overrides`), `prefab_apply`/`prefab_revert`, 부품 삭제, 변형(Variant)은 Stage 3 콘텐츠에서 "프리팹이 너무 늘어난다"는 실제 필요가 생기면 위 UUID 규칙 위에 붙입니다.
- **플레이 중 프리팹 만들기·고치기**: 게임이 도는 동안 DevTools AI 채팅(에이전트)과 DevTools로 다음을 합니다.
  - **프리팹으로 저장**: 실행 중인 엔티티(하위 트리 포함)를 골라 `.prefab.json`으로 저장하고, 그 자리의 엔티티는 새 프리팹의 인스턴스가 됩니다.
  - **인스턴스 안 수정은 원본에 저장**: 인스턴스 안 엔티티를 고치면 실행 중에는 그 인스턴스에만 즉시 적용되고(변경 세트에 쌓임), 저장하면 프리팹 원본에 Patch-Back되어 같은 프리팹의 모든 인스턴스에 반영됩니다.
    저장 전에 영향받는 인스턴스 개수를 보여 줍니다.
  - **썸네일 브라우저**: DevTools에서 프리팹 목록을 썸네일로 보고 골라 에이전트 `prefab_spawn`으로 띄웁니다(사람과 AI가 같은 에디터 명령을 씀, AGENTS.md 규칙 `shared-editor-commands`).
  - **원본이 바뀌면 실행 중 인스턴스에 반영**: 프리팹 파일이 바뀌면(저장·외부 편집) 위 핫리로드 규칙으로 살아 있는 인스턴스에 반영합니다.
  - **에이전트 명령**: `prefab_create`(엔티티 → 프리팹), `prefab_spawn`, 프리팹 원본 수정 명령을 MCP 도구로 1:1 노출하고, 기존 변경 RPC와 같은 선검증 + 트랜잭션 규약을 따릅니다.
    AI 답변 하나 되돌리기(`AgentUndoJournal`)가 프리팹 생성·수정·스폰도 되돌립니다.
- **Stage 2 샘플 전환 (완료)**: First Person Sample 총알(`projectile_ball`)은 게임이 `Commands.SpawnPrefab`으로 띄우고, 총(`first_person_gun`: 부품·총구 화염·발사기)과 Third Person Sample 마네킹(`player_mannequin`)은 씬에 놓인 프리팹 인스턴스입니다.
  총의 발사기가 총구 화염을 가리키므로 발사기도 총 프리팹 루트로 옮겼고, 발사기는 부모 카메라의 시선으로 쏩니다(씬의 다른 엔티티는 인스턴스 안을 가리키지 않는 규칙).
- **ECS 규모 회귀 벤치마크는 M15로 옮김**: 프리팹이 한 번에 띄우는 엔티티가 수십 개라 M12에서는 규모 문제가 드러나지 않았습니다.
  엔티티 수가 처음 늘어나는 M15 NPC와 함께 변경 감지를 다룰 때 측정합니다(M15 "ECS 규모 벤치마크와 변경 감지").
- **완료 조건 밖 후보** (근거: [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md) 2.8·4): Bevy 비교에서 나온 구현안입니다.
  프리팹 구현 때 실제 필요(대량 스폰 시간, 게임 모듈이 인스턴스 완성 시점을 기다려야 하는지)를 확인하고 정합니다.
  씬·프리팹 파일 형식은 바꾸지 않습니다.
  - **프리팹 해석 결과 캐시**: 프리팹 JSON은 처음 쓸 때 한 번 해석(중첩 프리팹 평탄화, 기본값 채움, 에셋 키 해석)해 캐시하고, 인스턴스 스폰 때는 UUID 재매핑과 루트 `Transform`만 얹습니다.
    프리팹 원본이 바뀌면(핫리로드) 캐시를 버립니다.
    M26 프리팹 대량 스폰(2만 엔티티) 무히치 목표의 전제입니다(Bevy BSN 씬 캐시와 같은 방식).
  - **프리팹 인스턴스 준비 완료 메시지**: 게임이 "인스턴스가 다 들어왔다"를 알아야 하는 실제 경우가 생기면, 동기화 지점이 인스턴스 루트마다 한 번 생성 순서대로 메시지를 쌓고 게임 시스템이 다음 차례에 읽습니다(Bevy `Ready` 이벤트에 해당, 콜백이 아님).
    의존 에셋 로드를 기다리지 않습니다.
  - 채택하면 완료 조건에 추가: 준비 완료 메시지가 인스턴스의 모든 엔티티·컴포넌트가 생긴 뒤 인스턴스 루트마다 정확히 한 번, 생성 순서대로 쌓이는 회귀 테스트
- **완료 조건 (Exit Criteria)**
  - `PLANA_HEADLESS_ONLY=ON` 프리팹 스폰 검증 통과: 재로드 후 인스턴스 안 UUID 동일, 프리팹 하나가 한 틱에 통째로 들어옴, `Commands.SpawnPrefab`이 돌려준 `EntityRef`가 같은 틱 물리 전에 살아 있음, 씬 로드·게임 스폰·에이전트 `prefab_spawn`이 같은 경로를 탐
  - First Person Sample 총알·총기와 Third Person Sample 캐릭터가 프리팹에서 스폰되고, 샘플 C++ 코드에 이 물체들의 컴포넌트 값이 남지 않음
  - 플레이 중 에이전트 명령만으로 엔티티를 프리팹으로 저장 → 스폰 → 원본 수정 → 살아 있는 인스턴스 반영 → 되돌리기까지 하는 MCP E2E 시나리오 통과, 인스턴스 안 수정이 저장 시 프리팹 원본에 필드 단위로만 반영됨

---

## Stage 2: 샘플 게임 2종 (First Person Sample · Third Person Sample) (완료)
**목표**: 입력·캐릭터 이동·카메라·물리·레이캐스트 같은 기본 게임플레이 기능을 **장르 표준 샘플 게임 두 개**로 실전 검증하고, 새 게임을 시작할 때 복사해 쓰는 출발점으로 삼습니다.

- **성격: 장르 표준 샘플 (저장소에 커밋)**
  - 다른 엔진의 템플릿 프로젝트처럼 장르의 일반적인 구성(1인칭 사격, 3인칭 이동)만 따르고, 다른 엔진의 에셋·캐릭터 이름·레벨 배치는 가져오지 않습니다.
    저장소에 들어가는 에셋은 자체 생성 또는 CC0처럼 재배포 가능한 것만 씁니다(AGENTS.md 규칙 `local-only-content`).
  - 타이틀 고유 규칙은 각 샘플의 `IGameModule`에만 두고, 두 샘플이 함께 쓰는 기능(1인칭 카메라, 마우스 잠금 등)은 장르 중립 엔진 기능으로 넣습니다.
    상태 변경은 고정 틱 시스템에서만 하고 입력은 이름 있는 액션으로만 읽습니다(AGENTS.md 규칙 `multiplayer-ready`).
  - 실행기의 Debug 빌드로 열어도 부드럽게 플레이되어야 합니다.
- **프로젝트 (확정)**: `games/first_person_sample/`, `games/third_person_sample/`.
  폴더 이름이 `plana_project.json`의 `name`, `game://` 마운트, 게임 시스템 이름 접두사가 되므로 나중에 바꾸지 않습니다.
- **First Person Sample**: 1인칭 시점으로 걷기·질주·점프, 마우스로 시점 회전(커서 잠금), `primary_action`으로 CCD 구 강체를 쏘아 쌓아 둔 블럭 더미를 물리로 무너뜨립니다.
  총은 카메라의 자식으로 놓인 프리팹(내장 도형 메시)이고, 공도 프리팹으로 띄웁니다.
- **Third Person Sample**: 표준 마네킹(`ual_mannequin`, ARCHITECTURE "표준 휴머노이드")이 걷기·달리기·점프로 계단·경사로·높이가 다른 발판이 있는 코스를 지나 목표 발판(트리거 콜라이더)에 닿습니다. 3인칭 스프링암 카메라는 벽에 막히면 당겨집니다.
- **샘플을 위해 넣은 엔진 기능**: `FirstPersonCamera` 카메라 리그와 마우스 잠금(`lock_mouse`), 트리거 콜라이더의 겹침 이벤트, 내장 도형 `capsule`·`cylinder`·`cone`·`ramp`, 표준 휴머노이드 규격과 표준 마네킹, Debug 빌드에서도 부드럽게 돌도록 핵심 모듈 최적화와 수직동기화 틱 페이싱.
- **Debug 빌드 물리 비용** (기준 PC, 1080p Headless, 계속 움직이는 상자): 300개 2.0ms, 1000개 4.9ms, 2000개 9.8ms/프레임.
  블럭 더미 크기는 이 값으로 정합니다.
- **미룬 것 (확정)**: 조준점은 UI라서 M16 Runtime UI 위에서 넣습니다(임시 2D 오버레이는 만들지 않음).
  발사·충돌 효과음은 게임용 단발 사운드 API와 함께 M14 게임 오디오 때 넣습니다.
- **검증 항목**
  - 실행기에서 두 샘플을 Debug 빌드로 열어 기준 PC 60 FPS 유지, Release Headless 1080p 성능 게이트 통과, 같은 벤치마크에서 VRAM 사용량을 재 최소 사양 8GB 예산과 비교
  - AI 직접 플레이: 에이전트가 MCP `sim_step` 입력만으로 First Person Sample에서 블럭을 쏘아 위치가 바뀌는 것을, Third Person Sample에서 점프로 높은 발판에 오르는 것을 확인하는 자동 테스트
  - 샘플마다 고정 시점 골든 이미지 1장 이상
- **산출물**: 샘플 게임 프로젝트 2개, 추가한 장르 중립 엔진 기능, 샘플을 만들며 드러난 편집·제작 불편 목록(M22 범위 재계획에 사용)
- **결과**: 두 샘플과 AI 직접 플레이 테스트, 샘플마다 골든 이미지 1장(CI)이 들어갔고, 총알·총·캐릭터는 M12 프리팹입니다.
  기준 PC Debug 빌드에서 실행기로 두 샘플을 열어 약 60 FPS를 확인했습니다.
  Release Headless 1080p 측정(2026-12-08, 1,200프레임): GPU 0.25~0.29ms, 프레임 벽시계 0.30~0.39ms, VRAM 최대 378MB로 성능 게이트(GPU 6.0ms, 60 FPS)와 8GB 예산 안입니다(씬이 작아 그리는 물체 38~75개).
  편집·제작 불편 목록은 [STAGE2_EDIT_PAIN_POINTS.md](research/STAGE2_EDIT_PAIN_POINTS.md)이고, M21·M22 범위를 다시 정할 때 씁니다.
- **완료 기준**: 두 샘플을 실행기에서 처음부터 플레이할 수 있고, 총알·캐릭터·총기가 M12 프리팹으로 스폰되며(1인칭: 이동·조준·발사로 블럭 더미를 무너뜨림, 3인칭: 코스를 걷고 뛰고 점프해 끝까지 도달), 위 자동 테스트와 골든이 CI에서 통과

---

## M13: Interaction & Game Flow (`plana::gameplay`)
**목표**: 플레이어가 바라보는 물건을 이름 있는 액션 하나로 다루고, 메뉴 → 플레이 → 끝 → 다시 하기를 게임 흐름 상태 하나로 관리하며, 게임 규칙 사건을 메시지로 주고받습니다.

- **상호작용**: 플레이어가 바라보는 물건(문·서랍·스위치·주울 아이템)을 찾아 상호작용 안내 문구와 함께 내놓고, 이름 있는 액션 하나로 실행합니다.
  대상 찾기(시선 레이캐스트·거리)는 엔진에, 열쇠가 맞는지 같은 규칙은 게임 모듈에 두고, 안내 문구 표시는 M16 Runtime UI가 합니다.
  문은 물리 경첩 또는 애니메이션으로 열리고 NPC 길찾기에 반영됩니다(M15).
- **게임 흐름 상태**: 게임 모듈이 상태 열거형 하나(예: 메뉴·플레이·게임 오버)를 선언하고, 게임 시스템은 "이 상태에서만 실행"을, 엔티티는 "이 상태를 벗어나면 삭제" 표시를 가질 수 있습니다.
  상태 진입·종료 훅이 있고, 상태는 고정 틱에서만 바뀌며 `Inspect()`와 세이브(M17)에 들어갑니다.
  에이전트는 `game.set_state`로 바로 옮깁니다(Bevy `States`·`DespawnOnExit`와 같은 구조).
- **게임 이벤트**: 게임 규칙 사건(문 열림, 아이템 획득)은 엔진 메시지(고정 틱 시스템이 쓰고 같은 틱의 뒤 시스템들이 순서대로 읽는 버퍼형) 하나로 보냅니다.
  쓰는 즉시 다른 코드를 부르는 옵저버형은 두지 않으며, 에이전트가 쌓인 메시지를 읽고 넣을 수 있습니다.
- **완료 조건 밖 후보**: 게임이 씬을 바꾸는 요청과 엔티티 출처(씬·셀) 표시는 M26 스트리밍과 함께 정합니다(공포 샘플은 한 씬).
- **완료 조건 (Exit Criteria)**
  - 공포 샘플의 문·서랍·열쇠·메모를 엔진 상호작용으로 다루고, 에이전트가 이름 있는 액션 입력만으로 문을 열고 아이템을 줍는 Headless 시나리오 통과
  - 게임 흐름 상태 전환(메뉴 → 플레이 → 게임 오버 → 메뉴)에서 "이 상태에서만 실행" 시스템과 "상태를 벗어나면 삭제" 엔티티가 맞게 동작하는 회귀 테스트 통과

---

## M14: Game Audio (`plana::audio`)
**목표**: 효과음, 3D 음향, 사운드 큐, 벽 차폐, 방별 잔향, 환경음을 갖춥니다.
도시 규모 음원 관리·도플러·오디오 스트리밍은 M26·M28에서 합니다.

- **단발 효과음 API**: 게임 모듈이 고정 틱에서 "이 소리를 재생해" 요청을 남기고 오디오가 처리합니다(문·발소리·충돌음).
  같은 요청이 M15 소리 감지에 사운드 이벤트로 들어가고, Stage 2 샘플의 발사·충돌 효과음도 이 API로 넣습니다.
- **기본 3D 음향**: `AudioSync → AudioFrame` 읽기 전용 스냅샷 추출(Listener-Relative `float32` 좌표, `World`/`Physics` 비의존), 거리 감쇠와 좌우 패닝, `PCM18`/`ADPCM` Resident 로드.
- **사운드 큐**: 선언적 `.soundcue.json` `Tuning` + `Hot Reload`(범용 RTPC 파라미터, M5 발소리 `AnimationNotifyEvent`, 환경음 반복·무작위 재생).
- **벽 차폐와 방별 잔향**: 음원과 듣는 사람 사이를 물리 레이캐스트로 확인해 벽 너머 소리를 줄이고 먹먹하게 하며(Occlusion LPF), 방마다 잔향 영역(Reverb Zone)을 둡니다.
- **진행 순서**: 효과음·3D 음향·사운드 큐는 M15 소리 감지 전에, 벽 차폐·방별 잔향·환경음은 공포 샘플에 방이 여러 개 생긴 뒤에 넣습니다.
- **완료 조건 밖 후보**: 보이스 립싱크(보이스 오디오 엔벨로프·대역 분석 → 휴머노이드 `A/I/U/E/O` `MorphWeights` 실시간 가중치)는 대사가 있는 타이틀이 생길 때 넣습니다.
- **완료 조건 (Exit Criteria)**
  - 공포 샘플에서 발소리·문소리가 그 위치에서 들리고, 벽 너머 소리가 줄며, 방을 옮기면 잔향이 바뀜
  - 사운드 카드 없는 `PLANA_HEADLESS_ONLY` / CI 환경에서 오프라인 결정적 오디오 회귀 테스트 통과(거리 감쇠, 벽 너머 음원의 차폐 감쇠, 방별 잔향 전환 포함)
  - 효과음과 3D 음향을 켠 실시간 씬 60 FPS 유지

---

## M15: NPC AI (`plana::ai`, `plana::physics`)
**목표**: NPC가 길을 찾고, 시야와 소리로 대상을 감지하며, 데이터로 정한 행동을 고정 틱에서 결정적으로 실행합니다.
첫 사용처는 Stage 3 공포 샘플의 추적자(찾고, 쫓고, 숨으면 놓침)입니다.
소리 감지가 M14 효과음 요청을 쓰므로 그 뒤에 합니다.

- **길찾기**: 정적 NavMesh 경로 탐색(닫힌 문을 열고 지나가기 포함).
  Recast/Detour(`vcpkg` `recastnavigation`, `.cpp` PIMPL 격리)로 정적 콜라이더에서 오프라인 베이킹하고(`tools/cooker`, 씬 파일은 쓰지 않음), 경로 추종은 `CharacterMoveInputComponent`에 써서 연결합니다.
- **감지**: 시야는 시야각·거리 + 레이캐스트 차단, 소리는 M14 사운드 이벤트를 받아 거리와 벽 수로 줄어드는 들림 정도로 판정합니다.
- **물리 겹침 질의와 데이터 충돌 레이어 (`plana::physics`)**: 시야와 숨는 곳 판정에 쓰는 겹침 질의, 데이터로 정하는 충돌 레이어(씬 이전 단계 포함).
- **행동**: 데이터로 정의하는 행동(순찰·의심·추적·놓친 뒤 수색·복귀)을 선언적 상태 머신/행동 트리(`.behavior.json` `Tuning` + `Hot Reload`)로 실행합니다.
  엔진은 장르 중립 행동 실행기와 감지 차단까지 두고, 추적자의 행동 상태·수치와 숨는 곳·잡힘 규칙은 `games/<title>/`의 `IGameModule` 시스템에 둡니다.
  숨는 곳(옷장·침대 밑)에 들어간 플레이어는 그 장소를 직접 확인하지 않는 한 찾지 못합니다.
- **실행**: `ai.*` 스케줄된 시스템(AGENTS.md 규칙 `scheduled-systems`)으로 고정 틱 결정적으로 돌고, NPC 상태·경로를 `Inspect()`로 노출합니다.
- **조종 관계 통일**: 추적자가 `CharacterControllerComponent`를 함께 쓰기 전에 판단합니다.
  지금 "누가 무엇을 조종하는가"는 `gameplay::PlayerCharacterControlComponent`(붙은 캐릭터를 로컬 플레이어가 조종), 게임 모듈이 만들 탑승자↔운전자 링크, 카메라 리그의 `Target`/`Focus`(`EntityRef`)에 흩어져 있습니다.
  컨트롤러(플레이어 또는 AI) → 조종 대상 하나의 `world::EntityRef` 관계로 통일해 입력 라우팅·카메라 추적·승하차가 같은 원본을 읽게 하는 안이고, 기존 씬은 마이그레이션 스크립트로 변환합니다.
- **ECS 규모 벤치마크와 변경 감지 (`plana::world`)**: NPC가 늘어 엔티티 수가 처음 커지는 이 마일스톤에서 함께 다룹니다.
  1천·1만·10만 엔티티(25% 계층) 기준 `Each`·`SyncTransforms`·대량 스폰 시간을 재는 Catch2 벤치마크로 기준선을 잡고, 바뀐 컴포넌트만 처리하는 변경 감지(근거: [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md) 2.4)가 필요한지 이 수치로 정합니다.
  M12 착수 전 Release 실측(10만 엔티티, 벤치마크 코드는 커밋하지 않음): `Each<Transform>` 1.13ms(삭제·재생성으로 dense 순서가 섞인 뒤 2.50ms), 25% 계층 `SyncTransforms` 2.19ms(틱당 2회 + 렌더 씬 구성 1회로 프레임당 3~4회 호출), 빈 슬롯 5만 개 상태에서 2만 개 재생성 65ms.
- **완료 조건 (Exit Criteria)**
  - 공포 샘플에서 추적자가 순찰 → 소리·시야로 플레이어 감지 → 문을 지나 추적 → 숨은 플레이어를 놓침 → 수색 후 복귀를 거치는 Headless 시나리오 통과
  - 같은 입력으로 1,000프레임 재현 시 NPC 위치·상태 오차 `0.0`(멀티스레드 포함)
  - 추적자가 도는 공포 샘플에서 1080p 60 FPS 유지

---

## M16: Runtime UI (`plana::ui`)
**목표**: 게임의 메뉴·HUD·안내 화면을 **자체 ECS UI**로 만듭니다.
같은 UI가 M22에서 DevTools도 그리므로, 게임과 편집 도구가 UI 코드 하나를 씁니다.

- **자체 ECS UI (확정)**: UI 노드는 엔티티, 배치·스타일·위젯 상태는 컴포넌트입니다.
  UI 엔티티는 게임 `World`와 분리된 UI 전용 월드에 두어 틱 되감기·세이브·멀티플레이 동기화 대상에 들어가지 않고, 게임 상태는 UI 액션 요청으로만 다음 틱에 바뀝니다.
  화면은 씬과 같은 JSON 형식의 `.ui.json` 파일로 저장해 에이전트가 씬과 같은 조회·패치·캡처 도구로 다룹니다.
  외부 UI 라이브러리(`RmlUi`, Noesis, HTML 엔진)는 쓰지 않습니다.
- **편집기와 같은 UI (확정)**: 텍스트 입력(한글 IME 조합 포함)·긴 스크롤 목록·도킹 패널을 나중에 받을 수 있는 구조로 짜고, 그 위젯과 DevTools 이전은 M22에서 합니다.
- **UI 월드와 UI 시계 (확정)**: UI 월드는 게임 월드와 다른 타입 `ui::UiWorld`(내부는 `world::World`와 같은 ECS)로 두어 섞어 쓰면 컴파일 오류입니다.
  UI 시스템은 고정 틱이 아니라 매 프레임 실시간 UI 시계로 돌고, 게임이 일시정지되거나 되감겨도 계속 돕니다.
  UI 시스템도 엔진·게임 시스템과 같은 방식으로 이름을 붙여 스케줄러에 올리고 읽고 쓰는 컴포넌트를 선언합니다.
- **UI 전용 틀은 없음 (확정)**: `UiWorld`는 `world::World`, `SystemScheduler`, 씬 불러오기 코드를 그대로 쓰고, 게임 월드와 다른 것은 시계(매 프레임 실시간)와 단계 목록(Focus, Prepare, Layout, PostLayout, Stack)뿐입니다.
  UI용 스케줄러를 따로 두지 않고, 엔진 시스템 통일에서 단계 목록과 시계를 받도록 일반화한 `SystemScheduler`를 씁니다.
- **게임과 잇는 길은 둘 (확정)**: 게임 코드는 UI 엔티티를 만지지 않습니다.
  게임 -> UI: 게임 시스템은 화면 모델, 곧 리플렉션되는 기존 `GameResource`(예: `InteractionPrompt`)를 씁니다.
  `.ui.json`의 `UiBind` 컴포넌트는 `{to, from}` 목록(`to`는 `Text.Args` 같은 UI 필드, `from`은 `InteractionPrompt.Text` 같은 리소스 필드)이고, 매 프레임 리플렉션으로 값을 복사합니다.
  길이가 바뀌는 목록은 `UiList`(`from`, 항목마다 찍어 내는 템플릿 `.ui.json`인 `template`)로 그립니다.
  UI -> 게임: 버튼의 `UiAction`(`name`)이 다음 틱에 게임 `World`로 `UiActionRequest`를 보내고, 게임 모듈은 받을 이름을 `RegisterUiAction`으로 등록합니다.
  없는 리소스·필드, 타입 불일치, 등록되지 않은 액션 이름은 화면을 불러올 때와 `Hot Reload` 때 오류이고, 실패한 `Hot Reload`는 이전 화면을 유지합니다.
  `Hot Reload`는 UI 엔티티를 이름으로 맞춰 포커스와 스크롤 위치를 유지합니다.
- **Bevy UI 이름 (확정)**: 컴포넌트와 리소스는 Bevy UI 이름을 따릅니다: `Node`, `BackgroundColor`, `BorderColor`, `Text`/`TextFont`/`TextColor`, `ImageNode`, `Button`, `Interaction`, `InputFocus` 리소스, `ZIndex`, `ScrollPosition`, 게임 월드와 같은 `Visibility`/`ChildOf`.
  시스템 단계는 Focus -> Prepare -> Layout -> PostLayout -> Stack 순서입니다.
  Bevy와 다른 점은 별도 UI 월드, 배치 결과 `ComputedNode` 대신 엔진 상태 규칙의 `NodeRuntime`, `UiBind`/`UiList`, 옵저버 대신 `UiActionRequest`, 필수 컴포넌트가 빠진 엔티티를 거부하는 것(`Text`는 `Node`가 필요)입니다.
- **구현** (근거: [RUNTIME_UI_ARCHITECTURE_RESEARCH.md](research/RUNTIME_UI_ARCHITECTURE_RESEARCH.md))
  - **모듈 경계 (확정)**: `plana::ui`는 따로 된 모듈이고 등록 함수 하나(Bevy `UiPlugin`처럼)로 붙으며, 그 함수는 `plana::runtime`만 부름.
    이를 건너뛰는 Headless·서버 빌드에는 UI가 없음.
    게임은 `gameplay`만 링크하므로 게임이 쓰는 UI 타입(`UiActionRequest`, `OpenScreen`/`CloseScreen`, `RegisterUiAction`)은 `plana::ui`가 아니라 게임 월드 쪽(`gameplay`/`world`)에 둠.
    DLL 플러그인은 쓰지 않음
  - 배치는 Yoga(flexbox, MIT), 글자는 FreeType + HarfBuzz 셰이핑 + SDF 아틀라스(한글 표시, 입력기 제외) (완료)
  - `Text`는 문자열 표 키(`Key`)와 `{이름}` 자리에 들어갈 인수(`Args`)만 담고 글자 자체를 담는 필드가 없어, 플레이어가 읽는 모든 문자열이 번역 대상임 (완료)
  - 기본 글꼴은 Pretendard(OFL 1.1, `content/fonts/pretendard/`)이고, 글꼴에 없는 글리프는 기본 글꼴에서 가져옴.
    줄바꿈은 공백과 한글·한자 글자 사이(`WordOrCharacter`), 아무 글자 사이, 줄바꿈 문자에서만 중 고르고, 정렬은 왼쪽·가운데·오른쪽 (완료)
  - 글자 아틀라스는 쓰이는 글리프만 채우고(한글), 가득 차면 비우고 그 프레임의 글자를 다시 배치함 (완료).
    IME와 SDL3 텍스트 입력 이벤트는 그것을 처음 쓰는 텍스트 입력 위젯과 함께 M22에서 받음
  - 2D 그리기 목록은 DevTools와 같은 하나(`core::UiDrawList`)를 쓰고, `plana::ui`가 `plana::render`를 참조하지 않도록 `core`에 둠 (완료)
    `RenderGraph` 최종 오버레이 패스에서 Bindless 합성(둥근 모서리·그라디언트·블러는 단계적으로)
  - 그리기 목록 명령은 맨 삼각형이 아니라 모양·효과 종류와 그 값(둥근 사각형 SDF, 테두리, 그라디언트, 이미지, SDF 글자, 이후 블러·글로우·사용자 셰이더)을 담아, 나중 효과가 셰이더 하나씩으로 붙음
  - `UiTransform`(Bevy 이름): 배치 뒤에 적용하는 크기·회전·이동으로 다시 배치하지 않고, `UiTransition`이 움직임
  - 글자 단계는 글리프별 배치 결과(위치)를 컴포넌트 데이터로 내놓아 글자별 색·흔들림·타자기 효과를 붙일 수 있게 함
  - 화면 스택: 메모·인벤토리·메뉴 같은 화면 전체는 게임의 `OpenScreen`/`CloseScreen` 요청으로 열고 닫고, 상호작용 안내·조준점 같은 작은 HUD 조각은 바인딩된 `Visibility`로 보이고 숨김.
    화면마다 `input_mode`(`menu`는 게임 입력을 막고 `game`은 표시만)와 초기 포커스를 두고, 화면을 닫으면 포커스를 복원함.
    UI가 `InputFrame`을 먼저 보고 남은 입력만 게임에 가며, UI 이동은 `ui_*` 액션(기존 `ui_confirm`/`ui_cancel`과 방향)만 씀
  - `UiTransition`: 호버·누름 상태 변화와 화면 열기·닫기 페이드·슬라이드를 UI 시계로 진행.
    Headless 테스트는 UI 시계를 직접 정해 애니메이션 중간 프레임 Golden도 결정적으로 비교
  - 에이전트 `ui.*` 명령(조회·포커스·실행·캡처)
  - 해상도 대응: 길이는 1920×1080 기준 픽셀이고 `UiScale`이 화면에 맞춰 가로·세로 중 작은 비율 × 사용자 UI 크기로 늘이며, 남는 축은 퍼센트·flex가 채움.
    UI 루트는 `UiSafeArea`(창의 노치·둥근 모서리 + TV 오버스캔) 안에 배치 (완료)
  - 성능 기준: 노드 1000개 첫 배치·변화 없는 프레임·바뀐 프레임 시간과 글자 노드 500개의 첫 프레임·변화 없는 프레임 시간을 `tests/ui/TestUiPerf.cpp`가 재고 Release 빌드에서 측정값의 1.5배를 넘으면 실패 (완료)
- **진행 순서**: 엔진 시스템 통일 다음에 시작합니다.
  그리기 목록을 `core::UiDrawList`로 옮기기 (완료) -> `ui` 모듈 + `UiWorld` + `Node` + Yoga + 사각형 그리기 + Headless Golden (완료) -> 글자 (완료) -> `.ui.json` 불러오기·검사·`Hot Reload` -> `UiBind`/`UiList` -> `Button`/`Interaction`/`InputFocus`/`UiAction` -> 화면 스택 -> 에이전트 `ui.*` -> `ImageNode` + 스크롤·잘라내기 -> 샘플 화면 -> `UiTransition`.
  조준점은 글자 단계 직후 First Person Sample에서 먼저 써 볼 수 있습니다.
- **화면**: 상호작용 안내("문 열기"), 메모 읽기, 인벤토리, 시작·일시정지·설정 메뉴, First Person Sample 조준점.
  체력·탄약 같은 전투 HUD는 M24에서 넣습니다.
- **완료 조건 밖 후보**
  - 여러 기기 대응: DPI 배율, 터치 입력과 최소 터치 크기
  - 게임패드 마무리: 마지막으로 쓴 입력 장치에 맞춘 버튼 안내 아이콘 바꾸기와 진동(럼블).
    게임패드 버튼·스틱·데드존 입력과 연결·해제는 이미 있습니다(`content/config/input_actions.json`).
  - 디자이너가 만드는 키프레임 UI 클립(`UiAnimation`)
  - 게임 엔티티 `Uuid`를 따라가는 월드 고정 UI(이름표 등)
  - UI 머티리얼·셰이더 슬롯 효과: 디졸브, 글로우, 왜곡, 색수차
  - UI 파티클
  - `ImageNode`에 오프스크린 RenderTarget을 붙여 UI 안에 3D 캐릭터·미니맵 보이기
  - 타임라인·컷신이 움직이는 UI(자막, 레터박스)
- **완료 조건 (Exit Criteria)**
  - 공포 샘플의 상호작용 안내·메모·인벤토리·메뉴와 First Person Sample 조준점이 `plana::ui`로 동작
  - 윈도우 없는 `PLANA_HEADLESS_ONLY` / CI 환경에서 `.ui.json` UI Golden Diff·포커스 이동 자동 테스트 통과
  - Headless 실행과 `PLANA_HEADLESS_ONLY` 빌드에서 `plana::ui` 초기화 생략 확인 및 실시간 씬 60 FPS 유지

---

## M17: Save System (`plana::gameplay`)
**목표**: 게임 진행을 세이브 슬롯과 체크포인트에 저장하고 불러오며, 플레이어 쪽 파일이 엔진 버전이 바뀌어도 읽히게 합니다.

- **게임 모듈 상태 훅**: `IGameModule::SaveState()`/`LoadState()` JSON 훅(타이틀 상태 + 현재 씬 ID).
  M21 Fast Restart가 같은 훅을 씁니다.
- **세이브 슬롯**: VFS 쓰기 마운트 기반 세이브 슬롯 경로 규약.
  런타임 상태까지 담는 범용 직렬화·델타 저장은 M28에서 합니다.
- **체크포인트 세이브**: 정해진 지점에서 자동 저장하고, 문 열림·주운 아이템·열쇠·추적자 위치·게임 흐름 상태 같은 진행 상태가 함께 저장됩니다.
- **플레이어 파일 버전 이전**: 세이브·설정·입력 바인딩 파일에 버전을 적고, 옛 버전 파일을 엔진 C++가 새 형식으로 옮겨 읽습니다.
- **완료 조건 (Exit Criteria)**
  - 공포 샘플에서 세이브 슬롯 저장 → 재시작 → 로드 후 타이틀 상태·현재 씬·문과 아이템·추적자 위치·게임 흐름 상태가 그대로 복원되는 회귀 테스트 통과
  - 옛 버전 세이브·설정·입력 바인딩 파일을 불러오는 회귀 테스트 통과

---

## M18: Post Process (`plana::render`)
**목표**: 씬별 룩 프로필로 고르는 후처리를 넓힙니다.
첫 사용처는 어두운 실내를 손전등으로 탐색하는 Stage 3 공포 샘플입니다.

- **어두운 곳 노출**: 자동 노출이 어두운 실내에서 장면을 밝혀 버리지 않도록 노출 범위와 적응 속도를 룩 프로필로 정합니다.
- **화면 효과**: 필름 그레인, 비네트(씬별 룩 프로필 `Tuning`).
- 셰이더 변경은 전후 이미지를 나란히 놓고 확인합니다.
- **완료 조건 (Exit Criteria)**
  - 공포 샘플의 어두운 방·손전등 고정 시점 골든 이미지 통과와 1080p 60 FPS 유지
  - 사용자가 공포 샘플을 플레이하며 분위기를 확인

---

## M19: AI Playtest (`plana::agent`, `plana::runtime`, `scripts`)
**목표**: 사람이 보지 않는 동안 AI가 게임을 처음부터 끝까지 플레이해 고친 결과를 스스로 확인하고, 크래시를 같은 입력으로 다시 일으킵니다.
조작감·재미처럼 판단이 필요한 것은 사용자의 게임플레이 피드백으로 정합니다.

- **AI 자동 플레이테스트와 리포트 (`plana::agent`, `scripts`)**: AI 직접 플레이 경로(`sim_step`·`observe`·`IGameModule::Inspect()`) 위에 시나리오 파일과 실행기를 두어, 샘플을 정해진 목표(공포 샘플 탈출, 코스 끝 도달, 블럭 더미 무너뜨리기)로 플레이하고 목표 달성 여부·성능·짧은 영상을 리포트로 남깁니다.
- **크래시 재현**: 크래시 직전 입력 기록(`.replay.json`) 자동 덤프.
- **장시간 실행**: 장시간 부하 테스트(Soak Test), 16.6ms(60 FPS) 프레임 예산 리포트.
- **완료 조건 (Exit Criteria)**
  - 공포 샘플의 처음부터 탈출까지와 Stage 2 샘플 2종의 시나리오가 사람 없이 매일 돌고, 목표 달성 여부·성능·영상을 담은 리포트를 남김
  - 일부러 크래시를 낸 테스트에서 직전 입력 기록이 자동으로 남고, 그 기록을 재생하면 같은 틱에서 같은 크래시가 재현됨

---

## M20: Packaging (`plana::platform`, `plana::launch`, `tools/cooker`, `scripts`)
**목표**: 개발 도구 없이 단독 실행되는 배포 패키지(`.pak`·오프라인 `.spv`·`PLANA_SHIPPING`)를 만듭니다.

- **먼저 들어간 것**
  - **명령줄 인자 정리 (`plana::launch`)**: 모든 실행 파일의 옵션을 `plana::launch`의 표 하나로 정의하고 `--help`도 그 표에서 만듭니다.
    옵션 하나는 한 가지 일만 하고(창 없는 실행이 기본, `--window`·`--devtools`만 창을 엶), 씬은 별칭 없이 경로로만 받으며, DevTools는 `--devtools` 하나로만 엽니다.
  - **게임 진입점 분리 (`plana::launch`)**: 개발 빌드의 게임 실행 파일은 `plana::cli_lib`(에이전트·DevTools·캡처)로, `PLANA_SHIPPING` 빌드는 `plana::launch`(runtime만 링크)로 시작하며 개발용 옵션을 거부합니다.
    `PLANA_SHIPPING` 구성은 `plana::agent`·`plana::devtools`·`plana::cli_lib`·테스트를 만들지 않고, CI가 샘플 게임을 이 구성으로 빌드해 게임 코드가 도구 코드에 기대면 링크 오류가 납니다.
    공포 샘플은 첫 뼈대부터 이 CI 빌드에 넣습니다.
- **VFS `.pak` 아카이브**: 개발 폴더 ↔ `.pak` 투명 전환(동일 논리 경로), 청크 단위 읽기(M26 스트리밍 대비).
- **오프라인 `.spv` 셰이더 쿠킹**: `tools/cooker`가 Slang → SPIR-V를 미리 컴파일하고, Shipping 빌드는 런타임 `ShaderCompiler` 없이 쿠킹된 `.spv`만 로드합니다.
- **텍스처 블록 압축 쿠킹 (`tools/cooker`)**: 색 텍스처는 `BC7`, 노멀은 `BC5`, HDR은 `BC6H`로 쿠킹합니다.
- **`PLANA_SHIPPING` 배포 빌드**: 런타임 Slang 컴파일러·Validation Layers도 컴파일 타임에 뺍니다.
- **프로젝트별 패키지 스크립트**: `plana_project.json` 기반으로 실행 파일 + `.pak` + 런타임 DLL + 라이선스 고지를 하나의 배포 폴더/압축 파일로 만듭니다.
  로컬 전용 경로(`content/local/`)는 패키징 단계에서 거부합니다.
- **완료 조건 밖 후보**: 파이프라인 캐시(`VkPipelineCache`를 디스크에 저장하고 다음 실행에서 불러와 처음 보는 재질·이펙트의 파이프라인 생성 끊김을 없앰, UE PSO 사전 캐싱·Unity GraphicsStateCollection).
- **완료 조건 (Exit Criteria)**
  - `.pak` 마운트 상태에서 기존 골든 테스트 재통과
  - 공포 샘플과 Stage 2 샘플 2종을 `PLANA_SHIPPING` + `.pak` 패키지로 만들어 개발 도구·Vulkan SDK가 없는 깨끗한 Windows PC에서 단독 실행(설치·실행·세이브 경로 확인, RTX 4060급 실기기 1080p 60 FPS 1회 측정)
  - 로컬 전용 경로의 에셋을 참조하는 프로젝트는 패키징이 실패하는 회귀 테스트 통과

---

## Stage 3: 공포 샘플 (M13~M20 검증)
**목표**: M13~M20을 함께 써 보는 작은 공포 게임 샘플을 만듭니다.
게임의 분량과 완성도가 아니라, 게임 루프 기반 기능이 한 게임 안에서 함께 동작하는지가 목적입니다.

- **구성 (확정)**: 1인칭이고 전투가 없습니다.
  회색 상자 건물 하나(방 여러 개), 손전등, 열쇠·메모, 문, 숨는 곳, 추적자 하나, 탈출 지점으로 이루어지고, 시작 메뉴 → 플레이 → 잡힘 또는 탈출 → 체크포인트에서 다시 하기의 흐름을 갖춥니다.
  `games/<name>/`(폴더 이름은 착수 때 정하고 바꾸지 않음)에 두고, First Person Sample 이동을 출발점으로 합니다.
  추적자는 표준 마네킹과 M10 로코모션을 씁니다.
  재배포 가능한 에셋만 쓰고(AGENTS.md 규칙 `local-only-content`), 타이틀 고유 규칙은 이 게임의 `IGameModule`에만 둡니다.
- **진행 순서 (확정)**
  1. 뼈대: 위 구성을 내장 도형·프리팹과 게임 코드로 만들고 곧장 다가오는 임시 추적자를 둡니다.
     에이전트가 `sim_step`만으로 탈출하는 테스트를 넣고, `PLANA_SHIPPING` CI 빌드에 넣습니다.
  2. M13 Interaction & Game Flow
  3. M14 Game Audio의 효과음·3D 음향·사운드 큐
  4. M15 NPC AI(추적자)와 M16 Runtime UI를 동시에
  5. M17 Save System
  6. 방을 늘려 M14 차폐·잔향·환경음과 M18 Post Process
  7. M19 AI Playtest
  8. M20 Packaging
- **막힘 목록**: 진행 중 엔진에 없어 막힌 것은 목록에 적고, 지금 마일스톤 범위면 넣고 아니면 Stage 3 뒤 재계획 후보로 둡니다.
- **엔진과 게임의 경계**: 상호작용 대상 찾기·흐름 상태·효과음·UI 시스템·NavMesh·감지·세이브 틀·후처리는 엔진에, 열쇠 규칙·메모 내용·화면 파일·추적자 행동 데이터와 수치·숨는 곳 규칙·레벨은 게임에 둡니다.
  게임이 애니메이션을 바꿀 때는 ARCHITECTURE 3.5 "게임 → 엔진 명령"대로 컴포넌트 필드와 요청으로 보냅니다.
- **검증 항목**
  - 배포 패키지(`PLANA_SHIPPING` + `.pak`)로 깨끗한 Windows PC에서 처음부터 탈출까지 플레이, RTX 4060급 실기기 1080p 60 FPS
  - 에이전트가 MCP `sim_step` 입력만으로 탈출까지 진행하는 M19 자동 플레이테스트
  - 세이브 후 다시 불러와 같은 상태(문·아이템·추적자 위치)에서 이어지는 자동 테스트
- **산출물**: 공포 샘플과 배포 패키지, 만들며 드러난 엔진 결함·제작 불편 목록(Stage 3 뒤 재계획에 사용)

---

## M21: Editor Commands, Undo & Fast Restart (`plana::runtime`, `plana::agent`, `plana::devtools`, `plana::gameplay`)
**목표**: 사람과 AI의 모든 월드 편집을 등록된 명령 하나로 모으고, C++ 재빌드 뒤에도 멈춘 자리에서 이어 플레이하며, 시뮬레이션을 과거 틱으로 되감습니다.

- **에디터 명령 층 (확정, `plana::runtime`, `plana::agent`, `plana::devtools`)**: M22에서 DevTools 패널을 새 UI로 옮기기 전에, 패널이 처음부터 이 위에서 짜이도록 만듭니다.
  - 모든 월드 편집(엔티티 생성·삭제·패치, 컴포넌트 추가·제거, 프리팹 스폰·생성, `Tuning` 패치)을 등록된 에디터 명령 하나로 만들고, MCP 도구와 DevTools(Inspector·Content Browser)가 같은 명령을 부릅니다.
    Inspector의 직접 필드 쓰기도 명령으로 옮깁니다.
  - 되돌리기 기록 하나(`UndoStack`): 사람과 AI의 변경이 시간 순서로 쌓이고 AI 답변 하나가 한 칸(`UndoStep`)입니다(지금 AI 답변 되돌리기의 월드 편집 부분을 여기로 합침).
    `EditorCommand` 호출과 `UndoStep`마다 출처 `EditSource`(Human, Agent(어느 에이전트·AI 채팅 세션))가 붙습니다.
    `scripts/`의 Python 도구는 JSON 파일을 직접 쓰고 에디터 명령·되돌리기 기록을 거치지 않으므로 값이 없고, 세 번째 값은 `EditorCommand`를 거치는 자동화가 실제로 생길 때 더합니다.
    에디터 명령 층을 부르는 테스트는 흉내 내는 경로의 값(Agent, UI 경로 테스트는 Human)을 씁니다.
    AI가 넘기는 인자가 아니라 명령이 들어오는 입구가 자동으로 채웁니다: 에이전트 IPC 서버·MCP 브리지는 Agent와 이미 아는 세션 ID, DevTools·에디터 UI는 Human입니다.
    그래서 MCP 도구 인자 목록에는 나오지 않고, 호출을 만드는 C++ 입구 코드에는 기본값이 없어 빠뜨리면 컴파일 오류입니다.
    출처는 되돌리기 목록, 편집마다 남는 로그 줄, 나중의 에디터 기록 패널에 보입니다.
  - 같은 엔티티를 사람이 잡고 있으면 AI 명령은 실패로 돌아갑니다.
    사람이 고른 엔티티를 에이전트가 읽는 조회를 둡니다.
  - 명령 등록부(`EditorCommandRegistry`)에서 MCP 도구 목록과 DevTools 명령 검색창(Command Palette) 항목이 함께 나옵니다.
    월드 편집 다음으로 데이터 파일 값(프리팹·파티클·머티리얼·애니메이션 그래프 파라미터)·실행 제어·확인 도구도 같은 등록부로 옮깁니다.
- **Fast Restart: C++ 재빌드 후 이어 플레이**: AI 에이전트가 C++로 기능을 구현하고 재빌드가 끝나면 **멈춘 그 자리에서 이어 플레이**합니다.
  엔진은 정적 링크이고 DLL 핫리로드를 하지 않으므로 실행 중 월드를 파일로 저장하고 프로세스를 다시 띄워 복원하며, 게임 모듈 상태는 M17 `SaveState()`/`LoadState()` 훅으로 담습니다.
  저장 형식 원칙은 ARCHITECTURE Fast Restart 항목을 따릅니다.
- **틱 스냅샷 & 리와인드**: 시뮬레이션을 과거 틱으로 되돌리고 거기서 이어 플레이하는 메모리 내 스냅샷입니다.
  디버깅·제작 도구로 만들며(게임 기능으로서의 되감기는 각 타이틀이 이 위에 얹음), 씬 재시작(0틱 복원)과 M23 클라이언트 예측 보정이 재사용합니다.
  되감기는 시뮬레이션만 되돌리고 저장 안 된 변경은 지킵니다.
- **편집/플레이 분리 (확정, `plana::runtime`, `plana::devtools`)**: Unity Play Mode·Unreal PIE처럼 DevTools의 Play가 편집 월드를 스냅샷으로 남기고 플레이 월드에서 게임을 돌리며, Stop이 그 스냅샷으로 편집 월드를 되돌립니다.
  플레이 중의 이동·스폰·물리 변화는 Stop 뒤에 남지 않고, 편집 상태에서 한 변경만 씬 저장 대상입니다.
  스냅샷은 틱 스냅샷 & 리와인드와 같은 저장 경로를 씁니다.
  그 전까지 DevTools Stop(`Esc`·`Shift+F5`)은 씬 파일을 다시 열어 일시정지하며, 이 항목부터는 편집 스냅샷 복원으로 바뀝니다.
- **세부 안** (근거: [REWIND_SNAPSHOT_RESEARCH.md](research/REWIND_SNAPSHOT_RESEARCH.md))
  - **Fast Restart 흐름**: 에이전트 `runtime.fast_restart`(또는 DevTools 버튼)가 이어하기 파일 저장 후 종료 → Ninja 증분 빌드 → 같은 씬·실행 옵션으로 다시 띄워 복원 → 일시정지 상태로 시작.
    빌드 실패 시 기존 실행 파일로 같은 지점에 돌아가고 빌드 오류를 에이전트에게 돌려줌.
  - **Fast Restart 저장 범위**: 모든 엔티티(실행 중 스폰 포함)·컴포넌트의 저장 가능 필드를 리플렉션 이름 기준 JSON으로, 게임 모듈 `SaveState()`·카메라·활성 입력 컨텍스트·적용 중인 `Tuning` 패치·에이전트 편집 기록(`SceneEditSet`)을 함께 저장(이어하기 파일은 VFS 쓰기 마운트 로컬 경로, 씬 파일은 건드리지 않음).
    런타임 전용 컴포넌트와 서브시스템 캐시는 다시 만들고 SpringBone 등은 M8 탐색과 같은 리셋 + 예열, 틱 스냅샷 이력은 버림(결정성 대상 아님).
    필드가 추가되면 기본값, 삭제·이름/타입 변경·컴포넌트 타입 삭제는 복원하지 않고 빠진 항목 목록을 로그와 `Inspect()`로 보고.
    게임 모듈 `LoadState()` 실패 시 월드만 복원하고 알림.
  - **스냅샷 내용**: 모든 컴포넌트 풀(런타임 전용 포함, 바이너리), World 리소스·엔티티 할당기·UUID 카운터·틱 번호, Jolt `PhysicsSystem::SaveState()`.
    서브시스템 캐시는 저장하지 않고 복원 후 재구성(AGENTS.md 규칙 `ecs-state-placement`).
    Jolt `RestoreState`의 바디 수·BodyID 일치 조건은 엔티티→BodyID를 함께 저장하고 `CreateBodyWithID`로 맞춤(조사 문서 2.2·5.2).
  - **키프레임 + 재시뮬레이션**: 일정 틱(예: 30틱)마다 키프레임을 링 버퍼(시간·메모리 예산 `Tuning`)에 쌓고 매 틱 `InputFrame`을 기록.
    틱 t 이동 = 가장 가까운 이전 키프레임 복원 + 재시뮬레이션, 재시뮬레이션 중에는 `FixedTime` 플래그로 효과음·디버그 드로우·로그를 막고 음악은 M8 오디오 클럭 탐색으로 맞춤.
  - **리와인드 조작**: DevTools 편집 모드 한 프레임 뒤로·타임라인 스크럽, 에이전트 `sim_seek`(뒤로 가기는 이 명령으로만).
    되감은 지점에서 진행하면 이후 기록 폐기.
    되감기·재시뮬레이션 직후 저장 안 된 변경을 월드에 다시 적용(예: 100틱에 밝기 10→20, 50틱으로 되감으면 복원 직후 20 재적용).
  - **비용 목표**: 현재 규모 씬(엔티티 수백, 캐릭터 1~3명)에서 스냅샷 1개 1MB 미만, 임의 틱 이동 50ms 미만, 기록 중 프레임 비용 증가 0.5ms 미만.
    오픈월드 규모 델타 스냅샷은 M28에서 판단.
- **게임을 끄지 않고 고치기 (`plana::agent`, `plana::asset`, `tools/cooker`, `scripts`)**: 게임이 꺼지는 경우를 C++ 수정 하나로 줄이고, 그때도 꺼져 있는 시간을 짧게 합니다.
  - **재빌드 단계별 시간 표시**: `engine_rebuild_restart`가 빌드·링크·다시 켜기에 걸린 시간을 채팅에 보여 줍니다.
  - **켠 채로 빌드**: 실행 중인 exe 이름을 바꿔 두고 게임을 켠 채로 빌드해, 성공했을 때만 재시작합니다.
    빌드가 실패하면 게임은 꺼지지 않고 오류만 채팅에 들어갑니다.
  - **AI용 쿠킹 도구**: 모델·텍스처·애니메이션 클립·오디오만 바뀐 작업은 엔진 재빌드 대신 게임을 켠 채로 `plana_cooker`를 돌리고 에셋 매니페스트를 다시 읽게 합니다.
  - **다시 쿠킹한 에셋 바꿔 끼우기**: 매니페스트를 다시 읽을 때 이미 불러온 메시·텍스처·재질·클립 중 바뀐 것을 다음 프레임부터 새 데이터로 씁니다(지금은 새 키 추가와 실패한 항목 재시도만 함).
    M22 원본 에셋 감시 쿠킹이 같은 경로를 씁니다.
  - **게임 모듈 코드 바꿔 끼우기**: 컴포넌트 구조가 그대로인 게임 시스템 함수 수정은 실행 중에 게임 모듈 코드만 바꿔 끼우고(Unreal Live Coding, Bevy 시스템 핫패치 방식), 컴포넌트 구조가 바뀌면 Fast Restart로 넘깁니다.
    Fast Restart 뒤에 판단합니다.
- **완료 조건 (Exit Criteria)**
  - 같은 편집을 MCP 도구와 DevTools 경로로 각각 했을 때 월드·변경 세트·되돌리기 기록이 같고, 사람·AI 변경이 섞여도 되돌리기가 시간 역순으로 한 칸씩 되돌리는 Headless 회귀 테스트 통과
  - Third Person Sample에서 달리는 중 Fast Restart(컴포넌트 필드를 바꾼 빌드로 재시작)를 하면 플레이어 위치·속도·게임 모듈 상태·에이전트 편집 기록(`SceneEditSet`)이 이어지고, 복원하지 못한 필드가 보고되는 Headless 회귀 테스트 통과
  - 두 Stage 2 샘플과 공포 샘플에서 진행 후 임의 틱으로 되감아 같은 입력으로 다시 진행했을 때 월드 해시가 처음 진행과 일치(물리·애니메이션·추적자 AI 포함)하고, 되감은 뒤 저장 안 된 변경이 월드에 다시 적용되며, 씬 재시작(0틱 복원)이 씬 파일을 다시 읽지 않고 처음 상태로 돌아감
  - DevTools에서 Play로 진행해 엔티티를 움직이고 스폰한 뒤 Stop하면 월드 해시가 Play 직전과 같고, 그 사이 씬 저장 대상 변경이 생기지 않는 Headless 회귀 테스트 통과
  - `SaveState`/`LoadState` 왕복과 게임 프로젝트·쇼케이스 씬마다 "스냅샷 → N틱 → 복원 → N틱" 월드 해시 일치 테스트(숨은 이월 상태 검출) 통과

---

## M22: Editor (`plana::ui`, `plana::devtools`, `plana::agent`, `plana::world`, `plana::runtime`, `tools/cooker`)
**목표**: **사람(DevTools)과 AI(MCP 에이전트)가 같은 규칙으로 월드를 고치고 저장하는 편집 워크플로**를 완성하고, DevTools를 M16 `plana::ui`로 옮겨 Editor로 바꿉니다.
범위는 Stage 2·3 샘플을 만들며 겪은 편집 불편 목록(Stage 2: [STAGE2_EDIT_PAIN_POINTS.md](research/STAGE2_EDIT_PAIN_POINTS.md))으로 Stage 3 종료 재계획 때 확정합니다.

- **핵심 산출물**
  - **DevTools를 `plana::ui`로 (확정)**: DevTools의 모든 패널을 M16 `plana::ui`로 옮기고 Dear ImGui를 엔진에서 뺍니다.
    이에 필요한 텍스트 입력(한글 IME 조합)·긴 스크롤 목록·도킹 패널 위젯을 `plana::ui`에 더하고, 옮기는 패널은 M21 에디터 명령 위에서 짭니다.
  - **통일 편집 모델: 저장 안 된 변경 목록 + 필드 단위 저장 (`plana::runtime`, `plana::devtools`, `plana::agent`)**: 사람(Inspector·`Tuning`·기즈모)이 바꾸든 에이전트(`entity_*`·`component.*`·`prefab_*`)가 바꾸든 모든 변경은 실행 중인 월드에 즉시 적용되고, 엔티티 UUID + 필드 경로 단위의 **변경 세트(Pending Changes)**에 출처(사람/에이전트)와 함께 쌓입니다.
    저장(DevTools `Ctrl+S`, 에이전트 `scene_save`)은 변경 세트에 있는 필드만 디스크 파일에 Patch-Back하므로 시뮬레이션이 움직인 값은 저장되지 않고 다른 사람의 변경도 보존됩니다(에이전트 `scene_save`와 DevTools Inspector 변경은 이미 이 방식).
    - **저장 의도는 추측하지 않음**: 에이전트는 "차 10대 띄워봐"(테스트)와 "가로등 2m 옮겨"(영구 변경)를 구분하려 하지 않습니다.
      저장은 사람의 `Ctrl+S`·"저장해" 요청, 또는 DevTools 없이 도는 헤드리스 일괄 작업이 끝에 명시적으로 부르는 `scene_save`로만 일어나며, 에이전트는 필요하면 "저장할까요?"라고 묻는 보조 역할만 합니다.
    - 변경 세트는 항목별 저장·폐기를 지원하고, 저장하지 않고 씬을 다시 불러오면 모두 사라집니다.
      씬 전환·종료 시 미저장 변경 개수를 경고합니다.
    - 엔진이 직접 쓴 파일 변경은 파일 감시가 전체 씬 `Hot Reload`로 처리하지 않습니다(자기 쓰기 무시 또는 바뀐 필드만 적용).
      플레이가 끊기지 않아야 합니다.
  - **에이전트 월드 에디터 명령 완비 (`plana::agent`, 기즈모보다 먼저)**: 사람 UI와 에이전트가 같은 에디터 명령을 쓰므로(ROADMAP 앞부분 원칙), 현재 `entity_spawn`·`entity_patch`·`entity_despawn`·`prefab_spawn`이 있는 명령 세트에 `component_add`·`component_remove`를 더해 MCP 도구로 1:1 노출합니다.
    또한 `render_capture`에 카메라 위치·방향(또는 카메라 엔티티 UUID) 지정을 추가해, 에이전트가 배치 → 지정 시점 캡처로 결과 확인 → 수정 루프를 스스로 닫을 수 있게 합니다.
    모든 명령은 기존 변경 RPC와 같은 선검증 + 트랜잭션 규약을 따릅니다.
  - **DevTools 플레이 / 편집 두 모드 (`plana::devtools`)**: 레이아웃·카메라·시뮬레이션 상태를 두 모드로 묶습니다.
    - **플레이 모드(Play)**: 일반 창 실행(`--window`) 중 `F1`로 토글하는 인게임 오버레이.
      게임이 계속 돌고 게임 카메라를 유지하며 Inspector·`Tuning` 슬라이더·Diagnostics로 실시간 조정합니다.
      기즈모는 쓰지 않습니다.
    - **편집 모드(Edit)**: 도킹 레이아웃(Hierarchy·Inspector 확대), 시뮬레이션 일시정지 + 한 프레임 진행(일시정지 상태로 열기, 메뉴 바 Play·Step 버튼, `F5`·`F6`은 이미 있음, `F4` 한 프레임 뒤로는 M21 틱 스냅샷), 자유 카메라, 뷰포트 클릭 피킹 + 3D 이동/회전/스케일 트랜스폼 기즈모.
      단축키 하나로 전환하며, 편집 모드에서 나오면 멈춘 지점에서 이어서 플레이합니다(저장된 배치로 리셋하지 않음).
    - 모드는 저장 규칙을 바꾸지 않습니다.
      어느 모드든 위 통일 편집 모델을 따릅니다.
  - **기본 사람 편집 UI (확정, `plana::devtools`)**: 아티스트·레벨 디자이너가 말 대신 손으로 배치합니다.
    뷰포트 다중 선택, 복제·삭제, Inspector 컴포넌트 추가·제거, 프리팹 만들기, 되돌리기·다시 하기(`Ctrl+Z`·`Ctrl+Y`), 명령 검색창.
    모두 M21 에디터 명령을 부르는 입구이고 같은 기능의 MCP 도구가 있습니다.
  - **이름을 Editor로 (확정)**: 기즈모·뷰포트 선택·프리팹 끌어다 놓기로 사람이 씬을 직접 편집할 수 있게 되면 PR 하나로 DevTools를 Editor로 바꿉니다(`plana::devtools` → `plana::editor`, 빌드 대상·메뉴·문서).
    플레이/편집 두 모드와 Debug 메뉴는 그대로 에디터 안에 있고 배포 빌드에서 빠지는 것도 같습니다.
  - **변경 표시 (`plana::devtools`)**: Inspector에서 변경 세트에 든 필드를 색으로 강조, 상단에 미저장 변경 개수 배지, 변경 목록에 출처(사람/에이전트) 표시.
    사람이 규칙을 외우지 않아도 "강조된 것만 저장된다"가 보이게 합니다.
  - **Blender 에셋 경로 (`tools/cooker`, `scripts`)**: Blender는 **에셋만** 만듭니다.
    모델·모듈형 건물 키트·지형(하이트맵/메시)·도로/보도 커브 같은 형상 데이터를 glTF(커스텀 프로퍼티 `extras` 포함)로 내보내고 `tools/cooker`가 에셋으로 쿠킹합니다.
    Blender 경로는 `.scene.json`/`.prefab.json`을 만들거나 덮어쓰지 않으며, 씬은 그 에셋을 참조하는 엔티티와 Transform만 가집니다.
    따라서 씬 파일을 쓰는 주체는 에이전트와 DevTools뿐이고 둘 다 필드 단위로 저장해, 에셋을 다시 내보내도 배치·튜닝이 덮이지 않습니다.
    에이전트는 필요하면 Blender CLI 헤드리스 내보내기로 같은 경로를 실행할 수 있지만, CI는 Blender 없이 저장소에 커밋된 내보내기 결과(glTF)만으로 검증합니다.
- **DevTools 화면 구성 (확정)**: 메뉴 바(File·Debug·Settings), Hierarchy(엔티티 목록), Viewport(게임 화면), Inspector(고른 엔티티의 태그·컴포넌트 보기·고치기), Chat(AI 채팅), 아래쪽 Content Browser(M12 프리팹 썸네일)만 둡니다.
  진단·성능·로그는 Debug 메뉴 아래에 둡니다.
  모두 M16 `plana::ui` 위에서 만듭니다.
- **완료 조건 밖 후보: 에셋 에디터 (Asset Editor, 프리팹 먼저)**: 에셋 하나만 게임과 분리된 미리보기 장면(Preview Scene)에 띄워 집중해서 다듬는 공용 창 하나입니다(Unreal 에셋 에디터, Unity 프리팹 모드).
  프리팹을 먼저 하고, 파티클·머티리얼·애니메이션도 같은 틀로 엽니다.
  종류마다 따로 에디터를 만들지 않습니다.
  - Content Browser에서 열면 그 에셋 하나만 미리보기 장면에 뜨고, 배경·조명(중립 배경, 룩데브 낮·밤·실내)을 고르며, 카메라를 돌려 봅니다.
    파티클·애니메이션은 반복 재생과 처음부터 다시 재생을 합니다.
  - 값은 범용 Inspector로 고치고, 바꾸기 전과 후를 나란히 비교합니다.
    저장하면 그 에셋 파일만 바뀌고 게임 속 인스턴스에 핫리로드로 반영됩니다.
  - 에이전트도 같은 화면을 열고 캡처합니다(`prefab_thumbnail` 분리 장면과 같은 방식).
    필요해지면 곡선·그라디언트 편집기와 타임라인(애니메이션 이벤트 프레임)을 공용 위젯으로 붙입니다.
- **완료 조건 밖 후보: 편집 편의 기능과 빌드 없는 에디터**: 스냅(격자·회전)·정렬·프리팹 적용 같은 편의 기능은 레벨을 만들며 답답했던 순서대로 넣습니다.
  C++을 빌드하지 않는 아티스트용으로 미리 빌드한 에디터 실행 파일을 받는 경로는 실제 아티스트가 합류할 때 또는 M20 배포와 함께 만듭니다.
  지형 칠하기·식생 배치는 Stage 5에서 다시 봅니다.
- **완료 조건 밖 후보: 원본 에셋 감시 쿠킹 (`tools/cooker`)**: 개발 빌드에서 `plana_cooker --watch`를 별도 프로세스로 띄워 원본(glTF·텍스처·오디오)이 바뀌면 그 에셋만 다시 쿠킹하고 매니페스트를 갱신하며, 실행 중 게임에는 기존 매니페스트 핫 리로드로 반영합니다.
  Blender에서 다시 내보내면 플레이를 멈추지 않고 결과를 봅니다(Bevy Asset Processor 감시 방식).
- **완료 조건 (Exit Criteria)**
  - 에이전트 명령만으로 엔티티·컴포넌트·프리팹 인스턴스를 만들고 지우고, 카메라를 지정한 `render_capture`로 결과를 확인하는 MCP E2E 시나리오 통과
  - 에이전트로 배치 → 시뮬레이션 진행 → 일부 필드 수정 후 저장했을 때, 디스크 파일의 변경이 수정한 필드뿐이고(정규 JSON 기준 해당 줄만 diff) 시뮬레이션이 움직인 값은 포함되지 않는 회귀 테스트 통과(변경 세트 API로 Headless 검증)
  - 저장하지 않은 변경이 씬 재로드로 폐기되고, 항목별 저장·폐기가 동작하며, 엔진 자신의 저장이 전체 씬 `Hot Reload`를 일으키지 않음
  - 플레이/편집 모드: 편집 모드로 들어가면 시뮬레이션이 멈추고(틱 번호 고정), 1틱 진행이 정확히 1틱만 진행하며, 편집 모드에서 나오면 저장된 배치로 리셋하지 않고 멈춘 지점에서 이어 진행하는 회귀 테스트 통과
  - 기즈모 이동·회전·스케일이 변경 세트에 해당 엔티티 `Transform` 필드로만 정확히 기록되고(출처 사람), 저장 시 그 필드만 디스크에 반영되는 회귀 테스트 통과
  - 변경 표시: Inspector 강조·미저장 개수 배지·출처 표시가 변경 세트와 일치하고 저장·폐기 후 사라지는 회귀 테스트 통과(DevTools 상태 `Inspect()` 기준)
  - `entity_despawn`가 하위 트리 전체를 삭제하고 삭제된 UUID 목록을 돌려주며 고아 엔티티가 남지 않는 회귀 테스트 통과
  - 컴포넌트 교체: `component.add`·`entity_patch`로 이미 있는 컴포넌트(메시·스켈레탈 메시·조명·리지드바디 등 점검 목록의 대상)를 바꾸면 렌더·애니메이션·물리 외부 상태가 다시 만들어져 다음 프레임 결과에 반영되는 회귀 테스트 통과
  - 기본 사람 편집 UI의 각 동작(다중 선택 후 복제·삭제, 컴포넌트 추가·제거, 프리팹 만들기)이 같은 MCP 도구와 같은 결과·변경 세트를 내고, `Ctrl+Z`로 되돌려지는 회귀 테스트 통과
  - 형상만 다른 glTF 테스트 에셋 두 버전(Blender에서 미리 내보내 저장소에 커밋, CI에는 Blender 불필요)을 차례로 쿠킹해도 그 에셋을 참조하는 씬 파일과 배치·튜닝 값이 바뀌지 않는 회귀 테스트 통과
  - DevTools의 모든 패널이 `plana::ui`로 그려지고, 엔진이 Dear ImGui를 링크하지 않음

---

## M23: Multiplayer (`plana::net`, `plana::runtime`)
**목표**: M0~M20 동안 유지해 온 멀티플레이 친화 기반(`InputFrame`, `NetId`, `Uuid`) 위에 서버 권위 멀티플레이 계층을 완성하고, 플레이어 한 명이 호스트가 되는 리슨 서버로 함께 플레이

- **핵심 산출물**
  - `plana::runtime` 리슨 서버·클라이언트 모드: 호스트 게임 프로세스가 서버 권위 시뮬레이션과 로컬 플레이어를 함께 구동
  - `plana::net`: `INetTransport` 추상화(실제 UDP 소켓 + 단일 PC 디버깅·자동 테스트용 지연/손실 주입 인메모리 루프백), 안정 `NetId` 매핑 및 리플렉션 `Replicated` 속성 기반 엔티티 상태 직렬화/복제
  - **복제 엔티티 `Uuid`**: 서버가 만든 엔티티는 서버의 `Uuid`를 그대로 쓰고, 클라이언트가 예측으로 직접 만드는 엔티티는 `World::SetUuidNamespace(피어 번호)`로 서버 수열과 겹치지 않게 만든 뒤 서버 확인 시 서버 엔티티로 맞춥니다(ARCHITECTURE 3.5 원칙 2).
  - `InputFrame` 스트림 전송, 서버 권위 시뮬레이션 + 보행 캐릭터 클라이언트 예측/보정(Reconciliation, M21 틱 스냅샷·입력 기록·재시뮬레이션 재사용) 및 원격 엔티티 스냅샷 보간
  - 자동 테스트용 Headless 서버·클라이언트(`PLANA_HEADLESS_ONLY`) 통합/패킷 손실 시뮬레이션 테스트
- **완료 조건 (Exit Criteria)**
  - 리슨 서버 1대 + 클라이언트 3대가 테스트 장소를 보행·상호작용하며 예측/보정과 보간 검증 통과
  - 인위적 네트워크 지연/패킷 손실 조건에서도 서버 크래시·상태 발산(Desync) 없이 안정 복구

---

## M24: Combat (`plana::gameplay`, `plana::anim`, `plana::ai`, `plana::net`)
**목표**: Stage 4 코옵 전투 게임에 필요한 장르 중립 전투 기반을 M23 멀티플레이 위에서 만듭니다.
처음부터 서버 권위로 만들어, 싱글 전투를 나중에 멀티플레이로 옮기는 일이 없게 합니다.

- **핵심 산출물**
  - **공격 판정**: 애니메이션 이벤트 프레임에 맞춰 켜지는 판정 영역(근접)과 레이캐스트·투사체(사격).
    판정은 서버가 고정 틱에서 하고, 클라이언트는 결과를 예측해 먼저 보여 줍니다.
    피해·체력 같은 규칙은 게임 모듈에 둡니다.
  - **지연 보정**: 서버가 쏜 순간의 클라이언트 화면 기준으로 판정하도록 과거 위치를 되돌려 확인합니다(M21 틱 스냅샷 재사용).
  - **피격 반응과 여러 적**: 피격 반응 애니메이션, 여러 적 NPC가 함께 싸우는 M15 AI 확장(공격·포위·후퇴).
- **완료 조건 밖 후보**: 락온(M10 후보 "소울라이크 락온 이동"), 체력·탄약 HUD(M16).
- **완료 조건 밖 후보: GPU 스킨 캐시 (`plana::render`, 적 여러 명이 한 화면에 나오기 전에 측정 후 판단)**: 지금은 정점 셰이더가 포워드·외곽선·깊이 프리패스·그림자 캐스케이드마다 스키닝과 모프를 다시 계산합니다.
  패스별 GPU 타임스탬프로 정점 비용을 재고, 크면 컴퓨트로 프레임에 한 번 변형한 버퍼(이전 프레임 결과 포함)를 모든 패스가 읽게 합니다(UE GPU Skin Cache, Godot 4 컴퓨트 스켈레톤).
- **완료 조건 (Exit Criteria)**
  - 리슨 서버 1명 + 클라이언트 3명이 지연·패킷 손실 조건에서 적 여러 명과 싸우는 Headless 시나리오에서 서버와 클라이언트의 판정 결과가 일치
  - 적 여러 명이 싸우는 테스트 장소에서 1080p 60 FPS 유지

---

## Stage 4: 4인 코옵 전투 게임
**목표**: M23 멀티플레이와 M24 전투 기반 위에 **전투가 있는 4인 협동 게임**을 `games/<title>/`로 만들어, 전투와 멀티플레이를 함께 검증합니다.
오픈월드 기술 없이 레벨 몇 개 규모로 만듭니다.

- **성격 (확정)**: 플레이어 최대 4명이 함께 적과 싸우는 협동 게임입니다.
  전투 규칙(피해·체력·공격 판정)은 처음부터 서버 권위로 만듭니다.
- **완료 조건 밖 후보**: 1인칭·3인칭, 근접·사격 여부, 방 만들기·참가 화면(M16), 중간 참가·이탈 처리.
- **검증 항목**
  - 리슨 서버 1명 + 클라이언트 3명이 지연·패킷 손실 조건에서 전투를 끝까지 진행하는 Headless 테스트
  - AI 직접 플레이: 에이전트 4명이 MCP `sim_step` 입력만으로 함께 끝까지 진행하는 자동 테스트
  - 배포 패키지로 4명이 함께 플레이, RTX 4060급 실기기 1080p 60 FPS
- **산출물**: 코옵 전투 게임과 배포 패키지, 만들며 드러난 엔진 결함·제작 불편 목록(M25 이후 재계획에 사용)
- **완료 기준**: 배포 패키지로 4명이 함께 처음부터 끝까지 플레이할 수 있고, 위 자동 테스트가 CI에서 통과

---

## M25: Vehicles (`plana::physics`, `plana::gameplay`)
**목표**: 오픈월드 이동과 교통(M28)이 쓰는 차량을 엔진에 넣습니다.
차량은 처음부터 M23 복제·예측 위에서 만듭니다.
M26 스트리밍의 고속 주행 검증도 이 차량으로 합니다.

- **핵심 산출물**
  - **차량 물리 (`plana::physics`)**: 바퀴·서스펜션·구동계 시뮬레이션은 엔진 물리(Jolt 차량 제약)에 둡니다.
    고정 틱에서 결정적으로 돌고 M21 틱 되감기 대상에 들어갑니다.
  - **장르 규칙은 게임 모듈**: 승하차·탑승자·운전 입력·튜닝 값 같은 규칙은 `games/<title>/`의 `IGameModule`에 둡니다.
    운전 입력은 이름 있는 액션으로 읽습니다.
  - **조종 관계**: 탑승자와 운전자 링크는 M15 "조종 관계 통일"에서 정한 컨트롤러 → 조종 대상 `world::EntityRef` 관계를 그대로 씁니다.
- **완료 조건 밖 후보**: 차량 튜닝 값(`.vehicle.json` `Tuning` + `Hot Reload`), 노면 재질(`SurfaceType`)별 마찰, 차량 카메라 리그, 타이어 스키드 데칼은 M28 날씨·데칼과 연결.
- **완료 조건 (Exit Criteria)**
  - 테스트 코스에서 차량 주행·제동·회전·승하차가 되는 Headless 시나리오 통과, 같은 입력 재현 시 차량 위치·속도 오차 `0.0`
  - 틱 되감기 후 같은 입력으로 다시 진행했을 때 월드 해시가 처음 진행과 일치(차량 포함)
  - 리슨 서버 + 클라이언트 3대가 함께 차량을 타고 달릴 때 예측/보간 검증 통과
  - 차량 여러 대가 달리는 테스트 장소에서 1080p 60 FPS 유지

---

## M26: Open World Streaming (`plana::world`, `plana::asset`, `plana::render`, `plana::ai`)
**목표**: Stage 1~2에서 다듬은 캐릭터·프리팹 자산을 수 km² 규모의 심리스(Seamless) 오픈월드로 확장

- **핵심 산출물**
  - **ECS 규모 대응 (스트리밍 착수 전 선행, `plana::world`)**: 스트리밍이 셀 단위 대량 스폰·해제를 반복하므로, M15 ECS 규모 벤치마크 기준선으로 확장성 병목을 찾아 해소합니다(결정적 순회 순서 유지).
    계층 표현은 `ChildOf` 컴포넌트이며 씬·프리팹 형식은 바뀌지 않습니다(확정).
  - 대규모 월드 좌표 정밀도 검증(수십 km 영역 Camera-Relative Rendering 및 `JPH_DOUBLE_PRECISION` 물리 무결성 검증)
  - 월드 파티션(Grid Cell) 기반 비동기 스트리밍 로더 & 언로더(M12 `.prefab.json` 대량 배치·스트리밍 연동, `.pak` 청크 단위 스트리밍)
  - **VRAM 스트리밍 예산 관리**(밉맵 단계적 로드/해제 + `GpuAssetCache` 예산 제어, 텍스처 블록 압축 쿠킹은 M20)
  - HLOD(Hierarchical LOD v1: 셀 단위 병합 프록시 메시 및 거리 전환, 필요 시 원거리 임포스터 확장)
  - 지형(Terrain) 및 도로·보도 스플라인(Road/Sidewalk Spline) 기반 도시 블록 생성 파이프라인(대량 배치는 AI 절차적 생성·MCP, 정밀 지형·커브 형상은 M22 Blender 에셋 경로(glTF 커스텀 프로퍼티 `extras` → `tools/cooker` 에셋 쿠킹, 씬 파일은 쓰지 않음)를 확장해 에셋으로 만들고 배치는 에이전트·DevTools가 맡으며 C++ 에디터 저작 UI 미구축; 런타임 시각화는 `world::DebugDrawBuffer` 기반 셀 스트리밍·스플라인 디버그 드로우 토글로 제공)
  - `plana::ai` 확장: M15 정적 NavMesh를 셀 단위 타일 기반 스트리밍 NavMesh로 확장
  - **관심 영역 복제 (`plana::net`)**: 월드 파티션(Grid Cell) 기반 관심 영역(AOI, Area of Interest) 선별 복제.
    플레이어마다 가까운 셀만 받습니다.
- **완료 조건 밖 후보** (근거: [UNITY_ECS_COMPARISON.md](research/UNITY_ECS_COMPARISON.md), [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md) 2.1·2.7): ECS 규모 대응의 구체 순서입니다.
  착수 시 벤치마크로 실제 병목을 다시 확인하고 정합니다(`[determinism]`·`[world]` 테스트로 검증).
  1. **`World::Spawn` 빈 슬롯 재사용 O(log F)**: `FreeIndices`의 `min_element` + `erase`(O(F))를 min-heap으로 교체해 최소 인덱스 우선 재사용(결정성)을 유지하면서 대량 스폰 히치를 제거합니다.
  2. **`Each` 고정 비용 축소**: 첫 번째 템플릿 타입 대신 가장 작은 풀을 순회 기준으로 자동 선택하고(`Transform`을 첫 타입으로 두면 카메라 1개 조회도 전체 Transform을 순회), 풀별 정렬 상태 캐시로 매 호출 정렬을 생략하며, 후보 버퍼를 재사용하고 엔티티당 중복 sparse 조회를 제거합니다.
  3. **`SyncTransforms` 증분화**: 매 호출 살아있는 전체 엔티티를 순회하는 대신 부모가 있는 엔티티 목록과 변경(dirty) 플래그를 `World` 내부 캐시로 유지해 해당 엔티티만 처리합니다(계층 표현은 `ChildOf` 컴포넌트 그대로이며 씬·프리팹 형식은 바뀌지 않음).
  4. **시스템 안 데이터 병렬**: 엔티티가 많은 시스템은 `Each` 대상을 청크로 나눠 `JobSystem`에서 병렬 처리합니다.
     청크 결과는 EntityId 순서로 합쳐 결과가 스레드 수와 상관없이 같게 합니다.
  5. **같은 단계 시스템 병렬 실행**: 4 뒤에도 한 단계에 서로 순서가 없는 시스템이 많이 쌓였을 때만 켭니다.
     먼저 갖출 것: 읽기·쓰기를 구분하는 접근 API와 접근 검사(지금은 건드렸는지만 기록), 엔티티 생성·컴포넌트 추가·제거를 정해진 순서로 나중에 적용하는 명령 버퍼(지금은 파괴만), World 리소스 접근 기록.
     순서는 지금처럼 `After`/`Before` 선언으로만 정하고, 접근이 겹치지 않는 시스템만 동시에 돌립니다.
- **완료 조건 밖 후보: 잡 우선순위와 IO 스레드 (`plana::core`, `plana::asset`)**: 스트리밍의 파일 읽기·압축 해제를 프레임용 워커와 나눕니다.
  블로킹 파일 읽기는 IO 전용 스레드에서, 해제·파싱은 낮은 우선순위 잡으로 돌려 애니메이션·물리 잡을 밀어내지 않게 합니다(Bevy IO·AsyncCompute 풀, UE 태스크 우선순위).
- **완료 조건 밖 후보: 애니메이션 클립 압축 (`plana::anim`, `plana::asset`, `tools/cooker`)**: 클립 키프레임을 `f32` 그대로 두지 않고 ACL(Animation Compression Library, MIT) 같은 오차 제한 압축으로 쿠킹합니다.
  모션 매칭 데이터와 NPC 클립의 메모리를 재서 클 때 넣습니다.
- **완료 조건 밖 후보: 오디오 스트리밍 (`plana::audio`, `plana::asset`)**: 지금 `.paudio`는 파일 전체를 메모리에 올립니다.
  긴 환경음·음악은 청크 단위로 읽고 디코딩하며, 셀 언로드와 함께 소리 데이터도 내립니다.
- **완료 조건 밖 후보: 식생**: 지형 위 나무·풀의 GPU 인스턴싱 배치, 바람 흔들림, 거리별 밀도 감소와 HLOD·임포스터 연동.
- **완료 조건 밖 후보: 에셋 준비 완료 후 시뮬레이션 진입 (`plana::world`, `plana::asset`, `plana::runtime`)**: 씬 시작·프리팹 스폰은 필요한 에셋(메시·충돌 메시·텍스처·재질·애니메이션 클립)을 비동기로 모두 불러온 뒤, 한 틱에 함께 시뮬레이션에 들어갑니다.
  물리·게임 규칙 결과가 에셋 도착 시점에 따라 달라지지 않아 결정성·되감기·M23 복제가 같은 결과를 내고, 화면에 물체가 하나씩 튀어나오지 않습니다.
  게임은 준비 진행률로 로딩 화면을 그릴 수 있고, 지금 메인 스레드를 멈추는 충돌 메시 동기 로드(`PhysicsWorld`)도 이 단계로 옮깁니다.
  아래 GPU 업로드 비동기화와 함께 구현합니다.
  - **에셋 해제 연결**: 참조 카운트·`AssetManager::CollectUnreferenced`·`GpuAssetCache::EvictUnreferenced`는 있지만 실제 경로에 연결되지 않아, 한 번 불러온 메시·텍스처가 프로세스가 끝날 때까지 남습니다.
    씬 전환·리로드·Fast Restart·프리팹 삭제에서 쓰이지 않게 된 에셋을 내리고, 셀 언로드도 같은 경로를 씁니다.
  - **진입 틱 규칙**: 진입 틱은 로딩 속도와 무관하게 정합니다.
    재생·테스트·되감기에서는 준비될 때까지 시뮬레이션 시간을 멈추고, 플레이 중에는 "N틱 뒤 진입"을 예약해 그때까지 준비되지 않으면 시간을 멈춥니다.
  - **자동 검증**: 로딩 지연을 바꿔도 월드 해시가 같음, 없는·깨진 에셋은 기본 에셋으로 진입하고 오류를 남김, 프리팹 인스턴스는 통째로만 진입, 대기 중 삭제 시 요청 취소와 참조 반납, 대기 상태가 스냅샷·Fast Restart에 남음, 에이전트 `entity_spawn` 응답에 대기 상태 표시.
- **완료 조건 밖 후보: GPU 업로드 비동기화 (`plana::rhi`, `plana::render`)**: 지금 메시·텍스처 업로드와 기하 아레나 확장 복사는 `Device::ImmediateSubmit`으로 진행 중인 GPU 작업이 끝날 때까지 CPU가 기다립니다.
  프리팹 대량 스폰 전에 프레임별 스테이징 링 버퍼에서 프레임 명령 앞쪽에 복사를 기록하는 방식으로 바꾸고, 필요하면 전송 전용 큐와 Timeline Semaphore로 넓힙니다(UE5 RHI 비동기 업로드, Godot 4 RenderingDevice 스테이징 버퍼).
  채택하면 완료 조건에 추가: 프리팹 대량 스폰·씬 로드 중 업로드 때문에 CPU가 GPU를 기다리는 프레임이 없음.
- **완료 조건 (Exit Criteria)**
  - 최소 4km × 4km 테스트 월드에서 고속 이동·차량 주행 시 메모리·VRAM 누수 및 스트리밍 히치(Hitch) 없이 60 FPS 유지
  - 스트리밍 셀 로드/언로드, `BC1`~`BC7` 텍스처 스트리밍 및 대규모 프리팹 스폰 Headless 자동 스트레스 테스트 통과
  - ECS 규모 벤치마크(10만 엔티티, 25% 계층)가 M15 기준선 대비 개선되고, 프리팹 대량 스폰(2만 엔티티)이 단일 프레임 히치 없이 완료

---

## M27: Atmosphere & Time of Day (`plana::render`)
**목표**: 시간대·대기·반사 표현을 도시 규모로 확장하고, 그 위에서 Toon 캐릭터 라이팅이 시간대에 맞게 따라가도록 함

- **핵심 산출물**
  - **프리패스 Early-Z 공유**: 포워드 패스가 프리패스 깊이를 공유하는 Early-Z로 전환합니다(Thin Normal/Roughness 타깃은 SSR과 함께 먼저 들어감, 림라이트도 같은 타깃을 입력으로 씀)
  - **동적 시간대(Day / Sunset / Night) · 대기 산란 & 반사**: 태양/달 궤도, 대기 산란 스카이, 시간대별 시분할 IBL 환경광 갱신, 거리/높이 볼류메트릭 안개의 원거리 확장, 야간 조명 자동 점등, 노면 러프니스(젖음) 반응과 그 위의 화면 공간 반사(SSR은 먼저 들어감) 조정(선언적 `environment.json` `Tuning` + `Hot Reload`)
  - **TOD 연동 캐릭터 라이팅**: 시간대·광원 환경에 따른 Toon 캐릭터 밝기·Ramp 자동 커브(`"toon"` `Tuning` 프로필 연동)
  - **반사·라이트 프로브 시간대 연동**: 박스 반사·라이트 프로브(`ReflectionProbeComponent`)는 먼저 구현되어 있습니다(`ReflectionProbeComponent`).
    M27에서는 시간대가 흐르는 동안 프로브를 나눠 다시 굽는 예산과, 하루 시간대별로 미리 구운 프로브를 섞는 방식을 정합니다.
- **먼저 들어간 렌더 기능**: 점광원 그림자(로컬 광원 그림자 아틀라스), 반사·라이트 프로브, Hi-Z 오클루전 컬링, 모션 블러, 블룸 확산, Thin Normal/Roughness 프리패스와 화면 공간 반사(SSR), PBR 다중 산란 에너지 보정, glTF `clearcoat`·`specular`·`ior` 재질 확장, 디테일 노멀 맵, 배경 PBR 룩뎁 씬(`lookdev_materials`)은 이미 있습니다(ARCHITECTURE 3.2).
  M27은 이것들을 시간대·도시 규모에 맞춥니다.
- **완료 조건 밖 후보: 배경·소품 PBR 품질**: 캐릭터는 Toon 셰이더를 그대로 두고, 건물·바닥·금속 같은 배경과 소품만 PBR 품질을 올립니다(원신·명조식 NPR 캐릭터 + PBR 배경 조합).
  기본 PBR(Metallic-Roughness, Cook-Torrance GGX, Split-Sum IBL, AO 기반 스페큘러 차폐)은 M3에 이미 있지만, 주변 반사가 씬 전체에 하나뿐인 하늘 큐브맵이라 실내·골목에서는 금속과 매끈한 바닥이 제 질감을 내지 못합니다.
  그래서 반사·라이트 프로브가 들어간 뒤에 착수하며, 후보는 다음과 같습니다.
  - glTF 재질 확장 `KHR_materials_sheen`(천)·`anisotropy`(브러시드 금속 결) 읽기
  - 큰 배경 면의 반복을 줄이는 버텍스 컬러 재질 블렌드(두 재질 층을 버텍스 색으로 섞음)
  - 배경 PBR 씬(`lookdev_materials`) 골든 이미지
- **완료 조건 밖 후보: 업스케일링**: RTX 4060급 실기기 측정에서 1080p 60 FPS가 빠듯하면, 낮은 내부 해상도로 그린 뒤 TAA 기록을 써서 올리는 시간적 업스케일러(FSR 계열 등)를 넣습니다.
  라이선스와 Toon 외곽선·얼굴 SDF 그림자의 깨짐을 함께 확인합니다.
- **완료 조건 밖 후보: 라이트 프로브 볼륨 (`plana::render`, `tools/cooker`)**: 공간에 일정 간격으로 깐 조도 프로브(SH) 격자를 굽고, 캐릭터·물체가 자기 위치의 간접광을 받게 합니다.
  시간대별로 구운 값을 섞어 실내·그늘 간접광이 시간대를 따라가게 하고, 상자 반사 프로브는 반사용으로 그대로 둡니다(Unity Adaptive Probe Volumes, UE Volumetric Lightmap, Godot LightmapGI 프로브).
- **완료 조건 밖 후보: 렌더 그래프 일시 리소스·비동기 컴퓨트 (`plana::render`, `plana::rhi`)**: 그래프가 일시 렌더 타깃을 직접 만들고 수명이 겹치지 않는 타깃끼리 메모리를 공유합니다.
  컴퓨트 패스(안개·GTAO·파티클)를 그림자 패스와 겹쳐 돌리는 비동기 컴퓨트 큐는 GPU 타임스탬프로 이득이 확인될 때만 넣습니다(근거: [GAME_ENGINE_DESIGN_COMPARISON.md](research/GAME_ENGINE_DESIGN_COMPARISON.md) 6, Frostbite FrameGraph, UE RDG).
- **완료 조건 (Exit Criteria)**
  - 주간·일몰·야간 도시 거리 테스트 씬(다중 광원 + SSR/Bloom/DoF) Golden Image Diff 통과 및 1080p 60 FPS 유지
  - 시간대 전환 중 Toon 캐릭터 클로즈업이 `"toon"` 프로필 커브를 따라 Golden Image Diff 통과

---

## M28: Living Open World (`plana::ai`, `plana::render`, `plana::gameplay`, `plana::audio`)
**목표**: 대규모 보행자 군중·교통 AI와 날씨/물리 VFX, 범용 세이브 시스템을 통합해 Stage 5 오픈월드 게임을 만들 수 있는 엔진 기능을 완성하고, 도시 버티컬 슬라이스(`games/mini_city`)로 검증

- **핵심 산출물**: 네 부분은 서로 기다리지 않고 따로 진행하며, 부분마다 완료 조건이 있습니다.
- **군중·교통 (`plana::ai`)**
  - 도로 그래프 기반 차량 교통(Traffic) + 보행자/동행 NPC 군중(Crowd, M5 모듈형 파츠·스키닝 LOD 및 M6 서브컬처 셰이딩 연동) 시뮬레이션
  - **완료 조건 밖 후보: CPU 프레임 병렬화 (`plana::runtime`, `plana::render`, `plana::rhi`)**: 군중·교통으로 CPU가 병목이면 `RenderScene` 추출 경계를 써서 시뮬레이션 N+1과 렌더 N을 겹치고, 워커 스레드별 명령 풀로 그리기 명령을 병렬 기록합니다.
    `Inspect`의 틱 CPU 시간과 그리기 CPU 시간 합이 틱 예산에 가까워지는 장면이 생기면 시작하고, 입력 지연 증가를 함께 측정합니다.
    렌더 보간은 그대로 쓰되 렌더 쪽이 월드 대신 틱마다 넘겨받은 복사본을 읽고, 아직 틱이 가져가지 않은 시점 입력을 넘겨받으며, 3인칭 카메라의 프레임별 벽 검사는 시뮬레이션이 바꾸는 물리 월드를 조회하지 않게 바꿉니다(근거: [GAME_ENGINE_DESIGN_COMPARISON.md](research/GAME_ENGINE_DESIGN_COMPARISON.md) 7, UE 렌더 스레드, Bevy 파이프라인 렌더링).
  - **완료 조건**: 보행자 군중·교통·차량 주행이 도는 도시 구역에서 60 FPS 유지
- **날씨·데칼 (`plana::render`)**
  - **날씨 & 물리 연동 VFX/파티클·데칼**: 비·눈·꽃잎 등 날씨 파티클(M11 파티클 시스템 위에 확장), `SurfaceType` 연동 타이어 스키드마크·발자국·충돌 데칼 파이프라인
  - **완료 조건 밖 후보: 물**: 강·바다·분수 같은 수면(반사·굴절·물결 노멀·물가 거품)과 날씨(비 웅덩이) 연동.
    오픈월드 기획에 물이 필요할 때 정합니다.
  - **완료 조건**: 날씨 VFX와 데칼을 켠 주/야간 다중 광원 도시 구역에서 60 FPS 유지
- **도시 음향 (`plana::audio`)**
  - **완료 조건 밖 후보**: M14 벽 차폐·잔향을 도시 규모로 넓히는 시분할 레이캐스트, 도플러, 논리/물리 보이스를 나눈 보이스 가상화(들리지 않는 음원은 믹싱하지 않고 우선순위로 실제 보이스 수를 제한).
  - **완료 조건**: 차량·군중·환경음 음원 수백 개가 있는 도시 구역에서 실제 믹싱 보이스 수가 상한 안에 머물고 60 FPS 유지
- **세이브 확장·검증 도시 (`plana::gameplay`)**
  - `plana::gameplay` 고도화(M17 `SaveState`/`LoadState` 훅 위에 선언적 JSON 이벤트/트리거 `Hot Reload` 및 델타 상태 세이브/로드·스키마 버전 관리 확장 — Stage 3 세이브 요구사항 반영) 및 검증용 도시 슬라이스(`games/mini_city`) 조립(M19 AI 자동 플레이테스트로 도시 규모 시나리오 검증)
  - **완료 조건**: 군중·교통·날씨 VFX·공간 음향·런타임 UI가 통합된 검증 도시(`games/mini_city`)에서 60 FPS 유지
  - **완료 조건**: AI 에이전트가 Headless/실시간 환경에서 자동 플레이테스트 및 성능 리포트 생성 가능, 오픈월드 규모 `PLANA_SHIPPING` + 스트리밍 `.pak` 단독 실행 검증 통과

---

## Stage 5: 오픈월드 게임
**목표**: M25~M28의 오픈월드 엔진 위에 **자유롭게 돌아다니는 서브컬처 오픈월드 게임**을 `games/<title>/`로 제작하여 PlanaEngine의 최종 목표(AAA 오픈월드)를 실제 타이틀로 검증

- **성격 (확정)**: 정해진 퀘스트 줄기보다 자유로운 탐험이 중심이고, 처음부터 여러 명이 함께 돌아다니는 멀티플레이와 Stage 4 전투가 들어갑니다.
- **구성**: Stage 1의 캐릭터 품질, Stage 2 샘플 게임의 기본 조작, Stage 3 공포 샘플에서 검증한 게임 루프·UI·사운드·NPC AI·패키징, Stage 3 뒤에 넣는 편집 도구, Stage 4 코옵 게임에서 검증한 멀티플레이·전투(M23~M24), M25~M28의 차량·스트리밍·시간대·군중·날씨를 하나로 묶는 첫 대형 타이틀입니다.
  세부 기획(배경 도시·이동 수단·할 거리·함께 하는 인원)은 Stage 4 종료 후 구체화하며, 배포 패키지에는 재배포 가능한 에셋만 넣습니다.
- **검증 항목**
  - 심리스 도시 탐험(보행·차량)에서 스트리밍 히치 없이 60 FPS, 장시간 플레이 Soak Test
  - 여러 플레이어가 서로 떨어진 셀에서 돌아다닐 때 관심 영역 복제로 대역폭이 예산 안에 머묾
  - 대화·컷신(Stage 1 타임라인 재사용)·세이브/로드를 타이틀 계층만으로 구현할 수 있는지
    컷신에 들어가기 전에 짧은 설계 검토를 거쳐, 지금 엔티티 하나(`TimelineComponent`)에 묶인 타임라인을 시퀀스 에셋 + 재생기 + 모듈별 트랙(퍼포머 포즈, 카메라, 조명, 오디오도 트랙 하나)으로 나눕니다.
    시계는 음악이 있으면 오디오 시계, 없으면 틱 시간으로 고릅니다.
  - 오픈월드 규모 배포 패키지의 실기기(RTX 4060급) 성능 재확인
- **산출물**: 오픈월드 게임 프로젝트와 배포 패키지, 만들며 드러난 엔진 결함·제작 불편 목록(이후 재계획에 사용)
- **완료 기준**: 배포 패키지로 도시 전역을 보행·차량으로 자유롭게 돌아다니고, 실기기에서 60 FPS와 장시간 플레이 안정성 확인

---

## 마일스톤 밖 후보
마일스톤에 묶지 않고, 적힌 착수 조건이 생기면 판단합니다.

- **데디케이티드 서버**: 렌더링·Vulkan·`plana::audio`·`plana::ui`를 뺀 시뮬레이션 전용 서버 모드(`--server`), 서버용 `.pak` 패키지(Linux 서버 빌드 후보), 운영(설정·로그·크래시 후 재시작), 다수 Headless 가상 클라이언트 부하 테스트.
  **착수 조건**: M23 리슨 서버로 감당할 수 없는 접속자 수를 노리는 게임을 만들 때.
- **C# 게임플레이 스크립트**: 미션·수배·NPC 행동·차량 조작 규칙·상점·무기 같은 게임플레이 시스템을 C#으로 짜서 C++ ECS 컴포넌트를 쿼리하는 안.
  렌더·물리·애니메이션·스트리밍·네트워크 동기화 같은 엔진 핵심은 C++에 둡니다.
  지금은 AI가 C++로 바로 구현하고 Fast Restart로 이어 플레이하므로 스크립트 언어의 이득(빠른 수정)이 작고, .NET 런타임·바인딩·멀티플레이 규칙 적용 비용만 생겨 보류합니다.
  **착수 조건**: 게임플레이 코드가 늘어 C++ 재빌드 시간이 Fast Restart를 방해하거나, AI 없이 콘텐츠를 직접 짜는 사람이 합류할 때.
  **지금 지킬 준비 원칙**: 게임플레이 로직은 ECS 컴포넌트와 공개 쿼리·`gameplay::*` 공개 API만 씁니다(AGENTS.md 규칙 `multiplayer-ready`와 같은 경계).
  그래야 나중에 같은 표면에 C# 바인딩만 붙이면 됩니다.

---

## 다음 즉시 실행 항목 (Next Immediate Action)
- **기반 마무리**: 진행 중인 리플렉션 목록, 컴포넌트 재구성, 남은 모듈의 `core::Json`으로 JSON 읽기 경로 통일을 마칩니다.
- **AI가 헷갈리는 구조 정리**: 큰 파일을 책임별로 나누고(`AgentDispatcher.cpp`·`DevToolsApp.cpp`), 서비스 안에 숨은 엔티티별 상태를 컴포넌트로 옮깁니다.
- 이어서 Stage 3 공포 샘플의 뼈대를 만들고 M13으로 넘어갑니다.
