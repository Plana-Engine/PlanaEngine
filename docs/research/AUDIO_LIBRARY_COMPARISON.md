# M8 오디오 라이브러리 비교 (miniaudio · FMOD · Wwise · SoLoud · OpenAL Soft)

> 기준: PlanaEngine `main` e128321.
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> ROADMAP M8은 이미 `miniaudio`(+ `libopus` 쿠킹)를 백엔드로 정해 두었습니다.
> 이 문서는 그 선택을 라이선스·결정성·일시정지/틱 스텝/리와인드 관점에서 다시 검증하고, M8 구현 때 지켜야 할 조건을 정리합니다.

## 0. 범위와 출처 표기

**비교 대상**: miniaudio 0.11.26, FMOD Engine 2.03(Core/Studio), Wwise(Audiokinetic), SoLoud, OpenAL Soft 1.25.x.
공간 음향 확장 후보로 Steam Audio 4.8.1도 함께 봅니다.

**Plana 쪽 기준**: `main` da21f89의 ROADMAP M8(`plana::audio` 코어, 오디오 클럭, `StepOffline`)·M14(틱 스냅샷 리와인드)·M16(공간 음향·사운드 큐·립싱크)·M17(패키징), `Runtime.h`의 일시정지/`RequestSimulationStep`(DevTools F9 일시정지, F10 단일 틱 스텝).

**출처 표기**
- **[문서]**: 공식 페이지·공식 문서·소스 헤더 원문을 이번에 읽고 확인한 내용.
- **[소스]**: 저장소 파일(헤더, vcpkg 포트 등)에서 확인한 사실.
- **[추론]**: 위 사실과 Plana 구조에서 이끌어 낸 판단.
- **[미확인]**: 일반적으로 알려져 있지만 이번 조사에서 원문을 읽지 못한 내용.
  결정 근거로 쓰기 전에 확인이 필요합니다.

---

## 1. 결론 요약

**추천: miniaudio 유지(ROADMAP M8 그대로).**
M16 HRTF가 필요해지면 Steam Audio를 `ma_node_graph` 커스텀 노드로 붙입니다.

| 항목 | miniaudio | FMOD | Wwise | SoLoud | OpenAL Soft |
|---|---|---|---|---|---|
| 라이선스 | 퍼블릭 도메인 또는 MIT-0 택1 | 상용 EULA, 예산·매출별 유료 | 상용, 예산별 유료 | zlib/libpng | LGPL 2 이상 |
| 상업 출시 비용 | 없음 | 인디 무료(매출 연 $200k 미만 + 예산 $600k 미만), 그 외 $2k~$18k/게임 | 예산 $250k 미만 무료, $8k~ /플랫폼 | 없음 | 없음(단 LGPL 의무) |
| 크레딧 의무 | 없음 | FMOD 로고 필수(면제는 유료) | 원문 미확인 | 바이너리 표기 불필요 | LGPL 고지·재링크 허용 |
| 오프라인 수동 펌핑 | `noDevice` + `ma_engine_read_pcm_frames()` | `NOSOUND_NRT`/`WAVWRITER_NRT` + `System::update()` | [미확인] | [미확인] | [미확인] |
| 소스 공개 | 전체(단일 헤더) | 아니오(별도 문의) | 유료 티어만 | 전체 | 전체 |
| vcpkg | 있음(0.11.26) | 없음(로그인 후 SDK 다운로드 [미확인]) | 없음 | master 포트 없음 | 있음(1.25.2) |
| 기본 3D | 감쇠 4종·콘·도플러, HRTF 없음 | 풍부(Studio) | 풍부 | 기본 3D | 감쇠·도플러·방향성, HRTF, EFX 리버브 |
| 저작 도구 | 없음(코드·JSON) | FMOD Studio | Wwise 저작 도구 | 없음 | 없음 |
| 유지보수 | 활발(0.11.26) | 상용 지원 | 상용 지원 | 정체 신호(내장 miniaudio가 2021년 0.10.42) | 활발(1.25.2) |

핵심 이유는 세 가지입니다.
1. **결정성과 리와인드는 "누가 오디오 시간을 진행시키는가"에 달려 있습니다.** miniaudio는 장치 없이 엔진을 만들고 호출자가 원하는 프레임 수만큼 직접 믹스하므로, 시뮬레이션 틱이 오디오 시간을 소유하는 M8 설계와 정확히 맞습니다.
   FMOD도 NRT 출력으로 비슷하게 할 수 있지만 한 번의 `update`가 DSP 버퍼 단위로만 진행합니다.
2. **라이선스·배포 마찰이 없습니다.**
   퍼블릭 도메인/MIT-0이라 고지 의무조차 없고, vcpkg 포트가 있어 CI·AI 에이전트가 그대로 빌드합니다.
   FMOD·Wwise는 SDK 배포 방식 때문에 공개 CI 러너에서 빌드하려면 자격 증명이 필요할 가능성이 높습니다[추론].
3. **Plana는 데이터 주도(`.soundcue.json` + `Hot Reload` + `Inspect()`)로 사운드를 정의하는 계획입니다(M16).**
   미들웨어의 강점인 GUI 저작 도구와 사운드 디자이너 워크플로는 1인·AI 에이전트 중심 개발에서는 이점이 작고, 바이너리 뱅크가 AI 에이전트가 읽고 고치기 어려운 형식이라는 비용이 생깁니다[추론].

---

## 2. 라이선스와 상업 비용

### 2.1 miniaudio
- [문서] GitHub README: "Your choice of either public domain or MIT No Attribution". vcpkg 포트 라이선스 필드는 `Unlicense OR MIT-0`입니다[소스].
- [추론] MIT-0은 저작권 고지 보존 의무도 없으므로, 출시 전 서드파티 고지 파일(M17)에 넣지 않아도 됩니다.
  넣는 것은 자유입니다.
  기존 라이선스 점검 결론(miniaudio MIT-0, libopus BSD는 상업 출시 문제 없음)과 일치합니다.
- `libopus`(vcpkg 1.6.1, `BSD-3-Clause`)[소스]는 쿠커와 런타임 디코더 모두에 쓰이며 BSD 고지가 필요합니다.

### 2.2 FMOD
- [문서] fmod.com/licensing(2026 표기) 게임용 가격, 게임당:
  - **Indie**: 개발 예산 $600k 미만, "Free or $2,000".
    무료 인디는 "less than $200k revenue per year, on a small (under $600k) development budget" 조건.
  - **Basic**: 예산 $600k~$1.8M, $6,000.
  - **Premium**: 예산 $1.8M 초과, $18,000.
  - 모든 티어 "FMOD Logo: Required".
    로고 면제는 Basic $6,000, Premium $12,000이며 Indie는 면제 불가.
  - 상업 프로젝트는 FMOD 프로필에 프로젝트 등록이 선행 조건.
  - 비게임 용도에 "engines"가 포함되어 별도 계약 대상으로 명시돼 있습니다.
- [추론] Plana는 자체 게임을 위한 엔진이므로 게임 단위 라이선스로 충분할 가능성이 높지만, 엔진 자체를 배포하거나 외부에 제공하면 "engines" 조항으로 별도 계약이 필요해질 수 있습니다.
  소스는 "Contact Sales"라 기본 제공되지 않습니다.

### 2.3 Wwise
- [문서] audiokinetic.com/pricing/for-games:
  - **Indie**: 예산 $250k 이하 무료, 모든 플랫폼 무료.
  - **Pro**: 예산 $2M 이하, 첫 플랫폼 $8,000, 추가 플랫폼 $4,000.
  - **Premium** $25,000 / **Platinum** $45,000(첫 플랫폼), 추가 플랫폼 각 $15,000 / $20,000.
  - "A Wwise license is required for each platform used for your title."
  - 대안으로 출시 후 총매출 1% 로열티, GaaS 월정액 모델이 있습니다.
- [문서] Audiokinetic 블로그(라이선스 책임자 글): 예전 Starter 라이선스의 에셋 수 제한은 Indie 라이선스에서 없어졌고, 인디 키는 마일스톤마다 갱신되며 출시 후에도 6~12개월마다 예산 조건을 다시 확인합니다.
- [미확인] 크레딧·로고 표기 의무는 가격 페이지에 없었습니다.

### 2.4 SoLoud / OpenAL Soft / Steam Audio
- **SoLoud** [소스]: `LICENSE`가 zlib/libpng이고, 포함된 서드파티도 "no attribution in binary form is required"라고 명시합니다.
- **OpenAL Soft** [문서]: "LGPL 2 or later".
  기본 HRTF 데이터셋(SADIE II 기반)은 Apache 2.0.
  - [추론] LGPL은 정적 링크 시 사용자가 라이브러리를 교체해 재링크할 수 있게 해야 하므로, 사실상 DLL 동적 링크로 배포해야 합니다.
    기존 라이선스 점검에서 "GPL/LGPL 없음"을 유지해 온 방침과 어긋납니다.
- **Steam Audio** [소스]: `LICENSE.md`가 Apache License 2.0이며 vcpkg 포트(4.8.1)도 있습니다.
  Apache 2.0이므로 M17 고지 파일에 NOTICE를 포함해야 합니다.

---

## 3. 결정성과 일시정지·틱 스텝·리와인드

Plana의 요구는 다음과 같습니다.
- **M8**: 샘플 단위 오디오 클럭을 World 리소스로 노출하고, Headless/CI에서는 실제 장치 없이 고정 타임스텝으로 오프라인 펌핑(`StepOffline`)해 동일 입력 재생 결정성 오차 `0.0`.
- **DevTools**: F9 일시정지(일시정지 틱도 모든 시스템을 dt 0으로 돌리고 월드가 변하지 않아야 함), F10 단일 틱 스텝.
- **M8 탐색**: 같은 시각으로 탐색하면 탐색 전 위치와 무관하게 같은 결과.
- **M14 리와인드**: 키프레임 복원 + 입력 재시뮬레이션.
  재시뮬레이션 중 효과음 억제, 음악은 M8 오디오 클럭 탐색으로 맞춤.

### 3.1 miniaudio
- [문서] `ma_engine_config::noDevice = MA_TRUE`이면 장치를 만들지 않고, `channels`·`sampleRate`를 직접 지정한 뒤 `ma_engine_read_pcm_frames()`로 호출자가 믹스합니다.
  헤더 설명: 이 구성은 "offline processing"에 유용합니다.
- [문서] 엔진 전역 시간은 `ma_engine_get_time_in_pcm_frames()`로 읽고 `ma_engine_set_time_in_pcm_frames()`로 바꿀 수 있으며, 사운드 시작·정지를 PCM 프레임 단위로 예약할 수 있습니다(`ma_sound_set_start_time_in_pcm_frames`).
  사운드 탐색은 `ma_sound_seek_to_pcm_frame()`.
- [문서] 리소스 매니저는 기본으로 작업 스레드 1개에서 비동기 디코딩합니다.
  `jobThreadCount = 0`으로 두면 호출자가 `ma_resource_manager_next_job()`·`ma_job_process()`로 직접 처리할 수 있고, `MA_SOUND_FLAG_ASYNC`를 쓰지 않으면 동기 로드입니다.
- [추론] Plana에 맞는 구성:
  - **오디오 클럭의 원천은 시뮬레이션 틱**입니다. 48kHz에서 기본 고정 틱(`RuntimeConfig`의 `1.0 / 60.0`)은 정확히 800프레임이므로, `audio.*` 시스템이 매 틱 800프레임을 소비한 것으로 클럭을 진행시킵니다.
    오프라인(Headless/CI)에서는 같은 시스템이 `ma_engine_read_pcm_frames(800)`을 직접 호출합니다.
  - **실시간 재생**에서는 장치 콜백이 링 버퍼에서 읽고, 시뮬레이션이 링 버퍼를 채우는 방식(또는 장치 시간을 관측만 하고 드리프트를 보정하는 방식) 중 하나를 고릅니다.
    어느 쪽이든 게임 상태에 들어가는 값은 틱 기반 클럭이어야 리와인드·재시뮬레이션과 맞습니다.
  - **결정성 위협은 비동기 디코딩**입니다.
    디코드 완료 시점이 스레드 스케줄링에 따라 바뀌면 같은 틱에 나오는 샘플이 달라질 수 있습니다.
    ROADMAP대로 `.paudio`의 Raw Opus 패킷을 Plana 자체 `ma_data_source`로 디코딩하고, Headless에서는 `jobThreadCount = 0` 또는 동기 로드를 쓰면 이 경로가 사라집니다.
  - 부동소수 믹싱 결과는 같은 바이너리·같은 CPU 경로에서 재현되지만, SIMD 경로나 컴파일러가 다르면 비트 단위로 같다는 보장은 없습니다.
    골든 비교는 PCM 해시보다 허용 오차를 둔 비교가 안전하고, **게임 상태 결정성(오차 `0.0`)은 오디오 출력이 아니라 틱 기반 클럭에만 의존**하게 두면 이 문제가 시뮬레이션으로 번지지 않습니다.
  - **F9 일시정지**: 오디오 클럭을 멈추고(dt 0 틱은 프레임 0개 소비), 실시간 출력은 엔진을 정지하거나 마스터 그룹을 음소거합니다.
    클럭이 멈추므로 "일시정지 틱은 월드를 바꾸지 않는다" 규칙을 그대로 만족합니다.
  - **F10 틱 스텝**: 스텝한 틱 수 × 800프레임만큼 클럭을 진행시킵니다.
    소리를 들려줄지(그 구간만 출력) 무음으로 둘지는 DevTools 옵션으로 두면 됩니다.
  - **M14 리와인드**: 스냅샷에 오디오 클럭(PCM 프레임 수)과 음악 스트림 커서만 넣고, 복원 시 `ma_sound_seek_to_pcm_frame()`과 엔진 시간 설정으로 맞춥니다.
    재시뮬레이션 동안은 `GameStepInfo` 재시뮬레이션 플래그로 새 보이스 발사를 막고, 끝난 뒤 최종 틱 기준으로 음악만 탐색하면 됩니다.
    오디오 장치 상태는 스냅샷에 넣지 않습니다(AGENTS.md 규칙 `ecs-state-placement`의 서브시스템 캐시 원칙).

### 3.2 FMOD
- [문서] Core API `System::update` 설명: `FMOD_OUTPUTTYPE_NOSOUND_NRT`·`FMOD_OUTPUTTYPE_WAVWRITER_NRT`를 쓰면 "this function also drives the software / DSP engine, instead of it running asynchronously in a thread", 즉 실시간보다 빠른 처리가 가능합니다.
  `FMOD_INIT_STREAM_FROM_UPDATE`를 쓰면 스트림 엔진도 `update`에서 진행합니다.
- [문서(커뮤니티)] FMOD 측 답변(Stack Overflow 미러): NRT 출력은 `update` 한 번마다 `System::setDSPBufferSize`의 버퍼 길이만큼 생성합니다.
  예를 들어 48kHz, 1024프레임이면 약 21.3ms입니다.
- [추론] 오프라인 결정적 펌핑은 가능하지만, 틱 길이(800프레임)를 DSP 버퍼 길이에 맞추거나 버퍼 경계와 틱 경계를 따로 관리해야 합니다.
  실시간 모드에서는 FMOD 믹서 스레드가 자체 시계로 돌기 때문에, 오디오 클럭을 게임 상태에 넣으려면 miniaudio와 같은 틱 기반 클럭을 별도로 두어야 합니다.
  Studio 이벤트의 내부 상태(랜덤 컨테이너 선택, 이벤트 타임라인, 파라미터 보간)는 Plana 스냅샷에 들어가지 않으므로, 리와인드 후에는 이벤트를 다시 트리거하고 위치를 맞추는 수밖에 없습니다.
  Studio 랜덤 시드를 외부에서 고정할 수 있는지는 [미확인]입니다.

### 3.3 Wwise
- [미확인] Wwise에도 사운드 엔진을 호출자가 수동으로 렌더링하는 오프라인 렌더링 모드가 있는 것으로 알려져 있지만, 이번 조사에서 공식 문서 원문을 읽지 못했습니다.
  리와인드·랜덤 상태에 대한 판단은 FMOD Studio와 같습니다[추론].

### 3.4 SoLoud / OpenAL Soft
- [미확인] SoLoud는 `mix()`로 호출자가 직접 믹스할 수 있는 것으로 알려져 있고, OpenAL Soft에는 장치 없이 렌더링하는 `ALC_SOFT_loopback` 확장이 있는 것으로 알려져 있습니다.
  둘 다 이번에 원문을 확인하지 않았습니다.
- [소스] SoLoud 저장소의 `src/backend/miniaudio/`에 들어 있는 miniaudio는 v0.10.42입니다.
  현재 miniaudio는 0.11.26이므로 SoLoud를 쓰면 오래된 miniaudio를 간접 사용하게 됩니다. vcpkg master에 `soloud` 포트도 없습니다.

---

## 4. Windows / C++20 / Vulkan 통합

| 항목 | miniaudio | FMOD / Wwise | SoLoud | OpenAL Soft |
|---|---|---|---|---|
| 형태 | 단일 헤더(C), `.cpp` 하나로 구현 포함 | 미리 빌드된 DLL/lib + C/C++ API | C++ 소스 | C 라이브러리(CMake) |
| Windows 백엔드 | WASAPI 등, Null 백엔드 내장[문서] | WASAPI 등[문서: 출력 타입 목록] | WASAPI·XAudio2·SDL2·miniaudio[소스] | WASAPI 등 |
| vcpkg | 있음 | 없음 | 없음 | 있음 |
| PIMPL 격리 | 쉬움(ROADMAP 계획 그대로) | 가능 | 가능 | 가능 |
| `PLANA_HEADLESS_ONLY` | `noDevice`로 장치 코드 없이 동작 | NRT 출력 | [미확인] | loopback [미확인] |

- [추론] 오디오는 Vulkan 렌더러와 직접 얽히지 않으므로 그래픽 API는 선택 기준이 아닙니다.
  중요한 것은 빌드 재현성(vcpkg 매니페스트)과 CI(Lavapipe 러너, 사운드 카드 없음)입니다. miniaudio와 OpenAL Soft만 vcpkg 매니페스트에 넣는 것으로 끝나고, FMOD·Wwise는 SDK를 저장소 밖에서 받아 CI 비밀값으로 내려받는 단계가 필요합니다.
- [추론] miniaudio 구현부는 C이므로 Plana의 경고 수준(`/W4` 등)을 그대로 적용하면 경고가 나올 수 있습니다.
  구현을 포함하는 `.cpp` 한 파일에서만 경고를 낮추고 헤더는 `plana::audio` 공개 헤더에 노출하지 않는 것이 ROADMAP의 PIMPL 계획과 일치합니다.

---

## 5. 공간 음향(M16)과 확장성

- **miniaudio 내장** [문서]: 헤더 원문 "roughly on feature parity with OpenAL.
  HRTF and environmental occlusion are not currently supported".
  지원: 리스너·사운드 위치와 방향, 콘, 감쇠 모델 4종(none/inverse/linear/exponential, OpenAL의 `*_DISTANCE_CLAMPED`와 대응), 도플러.
- **M16 요구와 대응** [추론]:
  - 거리 감쇠·도플러·콘: miniaudio 내장으로 충분.
  - 차폐 LPF: ROADMAP대로 `plana::runtime`이 시분할 물리 레이캐스트로 차폐값을 계산해 `AudioFrame`에 넣고, miniaudio 저역통과 필터 노드(`ma_lpf_node`)의 컷오프를 바꾸면 됩니다. miniaudio에 차폐 기능이 없다는 점은 문제가 아닙니다.
    차폐 판정은 원래 `plana::physics` 쪽 일이기 때문입니다.
  - 리버브 존: 0.11.26 `miniaudio.h`에는 리버브 관련 코드가 없습니다[소스].
    간단한 리버브를 커스텀 노드로 작성하거나 Steam Audio 반사 시뮬레이션을 씁니다.
  - HRTF: Steam Audio(Apache 2.0, vcpkg 4.8.1)를 커스텀 노드로 연결합니다.
    Steam Audio의 공식 통합 대상은 Unity·Unreal·FMOD Studio·Wwise이고[문서], 커스텀 엔진은 core C API를 직접 써야 합니다.
    HRTF·반사·경로 기능 자체는 널리 알려져 있지만 이번에 홈페이지 원문은 확인하지 못했습니다[미확인].
- **OpenAL Soft**는 HRTF와 EFX 리버브·차폐를 기본 제공한다는 장점이 있지만[문서], LGPL 의무와 OpenAL API의 상태 기계 방식(전역 컨텍스트, 소스 핸들)이 PIMPL 경계 뒤에 숨기기에 miniaudio보다 무겁습니다[추론].
- **FMOD·Wwise**는 이 영역이 가장 강합니다(룸·포털, 리버브, 기본 HRTF 연동, 프로파일러).
  다만 Plana의 M16 범위(엔진음 RTPC, 발소리, 환경음, 차폐 LPF, 리버브 존, 립싱크)는 내장 기능 수준으로 충분히 구현 가능하다고 봅니다[추론].

---

## 6. 툴링과 AI 에이전트 워크플로

- [추론] Plana의 제작 방식은 텍스트 데이터(`.scene.json`, `.soundcue.json`) + `Hot Reload` + `Inspect()` JSON + Headless 회귀 테스트입니다. miniaudio는 저작 도구가 없지만, 그만큼 사운드 정의가 전부 Plana 쪽 텍스트 데이터에 남아 AI 에이전트가 읽고 고치고 테스트할 수 있습니다.
- [미확인] FMOD Studio는 JavaScript 스크립팅, Wwise는 WAAPI(원격 API)로 저작 도구를 자동화할 수 있는 것으로 알려져 있습니다.
  그래도 결과물은 저작 도구가 빌드하는 바이너리 뱅크이므로, 빌드 파이프라인에 GUI 도구 설치와 라이선스 키가 들어갑니다.
- [추론] 미들웨어의 실시간 프로파일러·라이브 업데이트는 큰 장점입니다.
  Plana에서는 `Runtime::Inspect()`의 오디오 항목(활성 보이스, 버스 레벨, 클럭, 가상화 상태)과 DevTools 패널로 대신합니다.

---

## 7. 추천과 M8 구현 체크리스트

**추천: miniaudio 0.11.x 유지.**
결정 근거는 (1) 호출자 주도 믹싱이 틱 기반 오디오 클럭·일시정지·틱 스텝·리와인드와 구조적으로 맞고, (2) 라이선스 의무와 비용이 없으며, (3) vcpkg·CI·AI 에이전트 워크플로에 추가 마찰이 없다는 것입니다.
FMOD·Wwise를 다시 검토할 시점은 외부 사운드 디자이너가 합류하거나, M16 이후 공간 음향 품질이 자체 구현으로 부족할 때입니다.
그때도 Steam Audio 노드를 먼저 시도하는 편이 비용이 작습니다.

M8에서 지킬 조건(ROADMAP 변경 제안이 아니라 구현 메모입니다):
1. `ma_engine`은 Headless/`PLANA_HEADLESS_ONLY`에서 `noDevice = MA_TRUE`, 48kHz, 2채널로 만들고 `audio.*` 시스템이 매 틱 정확히 `48000 / tickRate` 프레임을 읽습니다.
   틱 레이트가 48000을 나누어떨어지지 않으면 프레임 누적 오차를 정수로 관리합니다.
2. 오디오 클럭(World 리소스)은 소비한 PCM 프레임 수(정수)로 정의하고, 실시간 장치 시간은 관측과 드리프트 보정에만 씁니다.
3. `.paudio` Opus 디코딩은 Plana 자체 `ma_data_source`로 하고, Headless에서는 리소스 매니저 작업 스레드를 쓰지 않습니다(`jobThreadCount = 0` 또는 동기 로드).
4. 일시정지 틱은 프레임 0개를 소비하고, F10 스텝은 스텝한 틱 수만큼만 클럭을 진행합니다.
   실시간 출력의 음소거/재생은 DevTools 옵션입니다.
5. 탐색은 "클럭 설정 + 음악 `ma_sound_seek_to_pcm_frame()`"으로만 하고, 같은 시각으로의 탐색이 이전 위치와 무관하게 같은 PCM을 내는지 Headless 테스트로 고정합니다.
   이것이 M14 리와인드의 음악 동기화에 그대로 쓰입니다.
6. M17 서드파티 고지 파일에는 libopus(BSD-3), 추후 Steam Audio(Apache 2.0 NOTICE)를 넣습니다. miniaudio는 고지 의무가 없습니다.

---

## 8. 출처

- miniaudio: [GitHub README](https://github.com/mackron/miniaudio), `miniaudio.h` 0.11.26 헤더 문서(장치 없는 엔진, 엔진 시간, 리소스 매니저 작업 스레드, 공간화 절), vcpkg `ports/miniaudio/vcpkg.json`
- FMOD: [Licensing](https://www.fmod.com/licensing), [Core API Reference: System](https://www.fmod.com/docs/2.03/api/core-api-system.html)(`System::update`, `FMOD_OUTPUTTYPE`), Stack Overflow 질문 9082583(NRT 출력과 `update`, 미러로 열람)
- Wwise: [Pricing for games](https://audiokinetic.com/pricing/for-games), [Free Wwise Indie License](https://audiokinetic.com/en/blog/free-wwise-indie-license), [Wwise Licensing and Pricing Philosophy](https://blog.audiokinetic.com/en/wwise-licensing-and-pricing-philosophy/)
- SoLoud: [GitHub](https://github.com/jarikomppa/soloud), 저장소 `LICENSE`, `src/backend/`(miniaudio v0.10.42 포함)
- OpenAL Soft: [GitHub README](https://github.com/kcat/openal-soft), vcpkg `ports/openal-soft/vcpkg.json`
- Steam Audio: [GitHub README](https://github.com/ValveSoftware/steam-audio)(4.8.1, 지원 플랫폼·통합), `LICENSE.md`(Apache 2.0), vcpkg `ports/steam-audio/vcpkg.json`
- libopus: vcpkg `ports/opus/vcpkg.json`(1.6.1, BSD-3-Clause)
