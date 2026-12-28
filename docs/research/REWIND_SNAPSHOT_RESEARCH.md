# 리와인드용 상태 스냅샷 조사

기준: PlanaEngine `main` da21f89(C++로 만들던 때) · 대상: [ROADMAP.md](../ROADMAP.md)의 "틱 스냅샷 & 리와인드"와 Fast Restart, 멀티플레이 클라이언트 예측 보정

이 문서는 조사 결과입니다.
ROADMAP과 관련된 항목은 7장에 모았습니다.

표기:
- **[출처]** 공개 문서·소스에서 확인한 사실. 8장의 링크로 확인할 수 있습니다.
- **[코드]** 이 저장소(main `da21f89`)를 읽고 확인한 사실.
- **[추론]** 위 두 가지를 바탕으로 한 판단·제안.
  측정하지 않은 숫자는 모두 추정입니다.

---

## 0. 요약

1. **Jolt는 리와인드를 공식 지원하지만, "바디 구성이 같을 때"만입니다.**
   `PhysicsSystem::SaveState`/`RestoreState`는 시뮬레이션이 바꾸는 값(위치·속도·슬립·접촉 캐시·제약 상태)만 저장하고, 바디·제약의 추가/제거와 마찰 같은 설정값은 저장하지 않습니다.
   되감는 구간에 바디가 생기거나 사라졌으면 복원 전에 직접 맞춰야 하고, 이때 **BodyID가 저장 당시와 같아야** 합니다.
   [출처]
2. **`CharacterVirtual`은 `PhysicsSystem::SaveState`에 포함되지 않습니다.**
   캐릭터마다 `CharacterVirtual::SaveState`를 따로 불러야 합니다.
   Plana의 플레이어 캐릭터가 이 클래스를 씁니다.
   [출처][코드]
3. **Jolt 결정성 조건은 "같은 바이너리 + 같은 순서의 API 호출"입니다.**
   Plana의 Jolt 빌드는 `CROSS_PLATFORM_DETERMINISTIC=ON`이라 Jolt 계산은 CPU 제조사와 컴파일러가 달라도 같습니다.
   [출처][코드]
4. **ECS 스냅샷은 "컴포넌트 풀 통째 복사 + 엔티티 할당기 복사"가 가장 단순하고 빠릅니다.**
   Plana는 `EntityId`(세대 포함)와 `Uuid`를 함께 저장하므로, 할당기(`Slots`/`FreeIndices`)까지 복사하면 Bevy GGRS가 쓰는 엔티티 재매핑이 필요 없습니다.
   [추론]
5. **결정성 검증은 "매 틱 1~N틱 되감아 다시 돌려 해시 비교"가 업계 표준입니다.**
   GGPO의 SyncTest, bevy_ggrs의 `SyncTestMismatch`, Jolt 샘플의 "Check Determinism"이 모두 같은 방식입니다.
   리와인드 CI 테스트를 이 모양으로 만들면 숨은 이월 상태를 틱 단위로 찾을 수 있습니다.
   [출처][추론]
6. **ROADMAP 리와인드 계획(30틱 키프레임 + 입력 기록 + 재시뮬레이션)은 방향이 맞습니다.**
   다만 (a) BodyID 보존, (b) `CharacterVirtual` 별도 저장, (c) 제약 추가 순서 고정, (d) 복원 후 물리 동기화의 비교 기준값(`Last*`) 재설정 네 가지를 명시해야 합니다(7장).

---

## 1. Plana의 현재 상태 [코드]

| 항목 | 현재 | 리와인드에 주는 의미 |
|---|---|---|
| Jolt 버전·빌드 | 5.7.0, `DOUBLE_PRECISION=ON`, `CROSS_PLATFORM_DETERMINISTIC=ON` (`cmake/vcpkg-overlays/ports/joltphysics`) | Jolt 계산은 CPU·컴파일러가 달라도 같음. 엔진 쪽 부동소수점 계산은 같은 바이너리 안에서만 보장 |
| Jolt 객체 | 일반 바디, `VehicleConstraint`(차량), `CharacterVirtual`(캐릭터), `Ragdoll` (`PhysicsWorldInternal.h`) | 앞의 둘과 래그돌은 `PhysicsSystem` 안에 있어 `SaveState`에 포함, `CharacterVirtual`은 별도 |
| 바디 생성 | `BodyInterface::CreateAndAddBody` (ID는 Jolt가 할당). 생성·제거는 `EntityId` 정렬 순서로 실행 | 순서는 결정적이지만, 되감은 뒤 다시 만들면 BodyID가 달라질 수 있음 |
| 접촉 이벤트 | 리스너가 여러 스레드에서 받은 이벤트를 `DrainSortedEvents()`로 정렬 | Jolt 문서의 "리스너 호출 순서는 비결정적" 주의사항을 이미 처리 |
| 물리 동기화 | `TrackedBodyRecord`가 `LastPosition`/`LastLinearVelocity`/`SettingsHash`를 들고, 컴포넌트 값이 이와 다를 때만 Jolt에 씀(속도 변경 시 `ActivateBody`) | 복원 후 이 기준값이 현재 값과 다르면, 잠든 바디를 깨우는 등 원래 진행과 다른 호출이 생김 |
| World | `Slots`(세대·생존·Uuid), `FreeIndices`, `NextUuidCounter`, `Pools`(타입별 Sparse-Set), `Resources`(`shared_ptr<void>`) | 스냅샷은 이 다섯 가지를 모두 포함해야 함. 리소스는 타입 소거라 복사 방법을 따로 등록해야 함 |
| 기존 복사 기능 | `CloneRegisteredComponentsTo`는 빈 풀만 복사. `scene_save`는 저장 필드 JSON만 | 메모리 스냅샷 기능은 아직 없음 |
| 숨은 상태 규칙 | AGENTS.md 규칙 `ecs-state-placement`: 다음 틱이 읽는 상태는 엔티티 컴포넌트에(#61, #63) | 컴포넌트 풀만 복원해도 애니메이션·캐릭터 이월 상태가 돌아옴 |

---

## 2. Jolt 상태 저장·복원

### 2.1 API [출처]

```cpp
// PhysicsSystem
void SaveState(StateRecorder& inStream,
               EStateRecorderState inState = EStateRecorderState::All,
               const StateRecorderFilter* inFilter = nullptr) const;
bool RestoreState(StateRecorder& inStream, const StateRecorderFilter* inFilter = nullptr);

enum class EStateRecorderState : uint8 {
    None = 0, Global = 1 /* delta time, gravity */, Bodies = 2, Contacts = 4, Constraints = 8,
    All = Global | Bodies | Contacts | Constraints
};

// StateRecorder: StreamIn + StreamOut, SetValidating(bool), SetIsLastPart(bool)
// StateRecorderImpl: 메모리 구현. Rewind(), Clear(), IsEqual(StateRecorderImpl&)
// StateRecorderFilter: ShouldSaveBody / ShouldSaveConstraint / ShouldSaveContact / ShouldRestoreContact
// CharacterVirtual::SaveState / RestoreState, Constraint::SaveState / RestoreState (VehicleConstraint 포함)
```

v5.7.0 소스 기준 동작:
- `SaveState`는 상태 플래그 → (Global) 이전 스텝 dt·중력 → (Bodies) 바디 수, 각 바디의 `BodyID`·활성 여부·바디 상태 → (Contacts) 접촉 캐시 → (Constraints) 제약 상태 순으로 씁니다.
- `RestoreState`는 바디 수나 `BodyID`가 저장 당시와 다르면 `"Cannot handle adding/removing bodies"` 어서트 후 `false`를 반환합니다.
- `VehicleConstraint::SaveState`는 컨트롤러(엔진·변속기 상태)와 바퀴별 서스펜션·종/횡 마찰 파트를 저장합니다.
  차량 상태는 `Constraints` 플래그로 함께 저장됩니다.
- v4.0.0에 선택 저장(네트워크 복제용), v5.2.0에 여러 부분으로 나눠 저장·복원(`SetIsLastPart`)과 접촉 선택 복원(`ShouldRestoreContact`)이 추가되었습니다.

### 2.2 저장되지 않는 것 [출처]

Jolt 아키텍처 문서 "Rolling Back a Simulation" 절의 요지:
- 저장되는 것은 **업데이트 스텝이 바꾸는 상태(위치·속도 등)뿐**입니다.
  `SetFriction` 같은 설정 변경을 N+2틱에 했다면, N틱으로 되감을 때 마찰을 직접 되돌리고 재생 중 N+2틱에 다시 적용해야 합니다.
- 되감는 구간에 바디·제약을 추가/제거했다면 `RestoreState`는 동작하지 않습니다.
  N+1틱에 추가된 바디는 되감을 때 제거하고, 재생하며 N+1틱에 다시 추가해야 합니다.
- **되감을 때 BodyID가 같아야 합니다.**
  바디를 destroy/re-create하지 말고 remove/add 하거나, `BodyInterface::CreateBodyWithID`로 같은 ID로 만들어야 합니다.
- `PhysicsSystem::SaveState`는 **제약 순서에 의존**합니다.
  제약 추가 순서가 바뀔 수 있으면 `Constraints` 플래그를 빼고 각 제약의 `SaveState`를 직접 불러야 합니다.
- `CharacterVirtual` 헤더 주석: "a call to PhysicsSystem::SaveState will not save its state, you need to call CharacterVirtual::SaveState yourself."

### 2.3 결정성 조건 [출처]

Jolt 문서 "Deterministic Simulation":
- 시뮬레이션은 (1) 상태를 바꾸는 API를 **정확히 같은 순서로** 호출하고, (2) **같은 바이너리 코드**를 쓰면 결정적입니다.
  Jolt 문서는 같은 Windows 빌드라면 AMD·Intel 차이가 상관없다고 하지만, 옵션을 끄면 접촉 마찰이 쓰는 `rsqrtss` 명령의 결과가 제조사마다 다릅니다.
- `CROSS_PLATFORM_DETERMINISTIC`을 켜면 약 8% 느려지는 대신 컴파일러·구성(Debug/Release)·OS·아키텍처와 무관하게 같은 결과를 냅니다.
  같은 소스·같은 정의(`JPH_DOUBLE_PRECISION` 등)여야 합니다.
  앱 코드도 `/fp:precise`, FMA 축약 끄기, 표준 `sin`/`cos`·`std::sort`·`std::hash` 대신 Jolt 함수 사용을 권합니다.
- 주의사항: 브로드페이즈 쿼리는 비결정적이고, 내로우페이즈 쿼리는 결과는 같지만 순서가 바뀔 수 있으며, 리스너 콜백 순서와 `GetActiveBodies` 순서는 비결정적입니다.
- v5.7.0에서 `PhysicsSettings::mDeterministicSimulation`이 제거되어 시뮬레이션은 항상 결정적 모드입니다.
- 결정성 문서는 스레드 수를 조건으로 들지 않습니다.
  샘플 앱의 "Check Determinism"은 매 스텝 상태를 기록 → 되감기 → 다시 스텝해 비교하며, 여러 스레드에서 무작위로 바디를 추가/제거하는 테스트만 이 검사를 끕니다.

**[추론]** 스레드 수가 결정성 조건이 아니라는 점은 문서의 침묵과 샘플 동작에서 읽은 것이고, 명시적 문장은 확인하지 못했습니다.
"멀티스레드 포함 오차 0.0" 조건은 스레드 수를 바꿔 가며 테스트로 확인해야 합니다.

### 2.4 검증 모드 [출처]

`StateRecorder::SetValidating(true)`로 복원하면, 복원 스트림의 각 바이트를 읽기 전에 현재 상태로 채워 두어 값이 바뀌는 바이트(= 비결정적인 부분)를 잡을 수 있습니다.
전체 상태(`All`, 필터 없음)에서만 동작하고 부분 저장과는 함께 쓸 수 없습니다.
`StateRecorderImpl::IsEqual`로 두 스냅샷을 바이트 비교할 수도 있습니다.

---

## 3. ECS 월드 스냅샷 방식

### 3.1 사례 [출처]

| 사례 | 저장 단위 | 방식 | 엔티티 식별 | 검증 |
|---|---|---|---|---|
| **GGPO** (C, 격투) | 게임이 직접 만드는 버퍼 | `save_game_state`/`load_game_state`/`advance_frame`/`free_buffer` 콜백. 게임 상태는 "완전히 캡슐화되고 직렬화 가능"해야 하며 렌더링 없이 1프레임 진행할 수 있어야 함. RNG 상태도 게임 상태 | 게임 책임 | SyncTest 세션: 매 프레임 1프레임 롤백해 상태 비교, 체크섬 |
| **bevy_ggrs** (Rust ECS) | 등록한 컴포넌트·리소스만 | 타입별 `Strategy`(Clone/Copy/Reflect)로 저장. 롤백 로직은 `GgrsSchedule`에서 실행. `ConfirmedFrameCount` 이전 데이터는 폐기 | `Rollback` 마커 + `RollbackId`, 롤백 후 바뀐 `Entity`는 `RollbackEntityMap`으로 매핑 | `ComponentChecksumPlugin` 등으로 프레임 체크섬, SyncTest 불일치 시 `SyncTestMismatch` |
| **Photon Quantum 3** (C#, 결정적 ECS) | `Frame` 하나가 전체 게임 상태 | 예측 전에 확정(Verified) 프레임을 예측(Predicted) 프레임으로 복사. 3.1의 `CopyMode.Diff`는 마지막 복사 이후 쓰기 접근된 블록만 복사. `Frame.User`는 매 프레임 복사·직렬화되고 `FrameContext.User`는 롤백되지 않음(게임플레이 상태를 두면 디싱크) | 프레임 내부 | 서버 확정 입력 기반 |
| **Mortal Kombat X / Injustice 2** (NetherRealm, GDC 2018, 2차 정리 글 기준) | 가변 상태를 가진 모든 객체 | 롤백 창 크기의 링 버퍼(7프레임 롤백에 7개). 포인터 수정보다 memcpy·버퍼 교체 위주. 복원 2.7ms → 병렬화 후 1.3ms(데이터 2배). 직렬화 기반 작업에 약 1~2인년 | "Recreatables": 다시 만들어진 객체가 같은 해시면 기존 객체 재사용(효과음·파티클) | 입력 기록 오프라인 재생, 디싱크 "펜스포스트", 야간 소크 테스트. 출시 디싱크율 0.1% 미만 |
| **Overwatch** (GDC 2017, 2차 정리 글 기준) | 이동·무기·상태 스크립트 시스템 | 서버 권위 이동 스냅샷으로 되감고 버퍼된 입력 재생(클라이언트 예측) | ECS 엔티티 | 서버 권위 |

Rocket League(GDC 2018)는 공개 페이지에서 발표 요약만 확인되어 물리 엔진·틱 레이트·재시뮬레이션 방식은 이 문서에 쓰지 않았습니다.
확인하려면 발표 영상이나 슬라이드가 필요합니다.

### 3.2 방식별 비교 [추론]

| 방식 | 장점 | 단점 | Plana 적합성 |
|---|---|---|---|
| A. 타입별 풀 통째 복사(`ComponentPool<T>` 복사, Bevy Clone 전략·MK memcpy와 같은 계열) | 가장 단순, 빠름, 런타임 전용 컴포넌트 포함 쉬움 | `std::string`/`std::vector` 필드는 힙 할당 복사. 바이트 비교·해시에는 그대로 못 씀 | **키프레임 저장에 권장** |
| B. 리플렉션 바이너리 직렬화 | 표준 바이트열 → 해시·디스크 저장·네트워크에 바로 사용 | 복사보다 느림, 리플렉션에 없는 필드는 빠짐 | **월드 해시·Fast Restart 디스크 저장에 권장** |
| C. 변경 블록만 복사(Quantum Diff) | 대부분 안 바뀌는 씬에서 저렴 | 쓰기 추적 필요(Plana는 블록 쓰기 버전 검토 중) | 오픈월드 델타 스냅샷 때 검토 |
| D. 매 틱 전체 저장(GGPO/MK) | 되감기 즉시 | 메모리 = 틱 수 × 스냅샷 크기 | 디버깅 리와인드에는 과함. 멀티플레이 짧은 롤백 창에서는 이 방식 |
| E. 키프레임 + 입력 기록 + 재시뮬레이션(ROADMAP 계획) | 긴 기록을 적은 메모리로 | 이동 비용 = 복원 + 최대 29틱 재시뮬레이션 | **ROADMAP 계획 유지** |

Plana에 맞는 조합 [추론]:
- `IComponentPool`에 `CaptureSnapshot()`/`RestoreSnapshot()` 가상 함수를 추가해, 타입이 아는 방식(A)으로 dense 배열·sparse 페이지·`EntityId` 목록을 복사합니다.
  복원은 풀 내용 교체이므로 풀 순서와 반복 순서가 원래대로 돌아옵니다.
- 엔티티는 `Slots`·`FreeIndices`·`AliveCount`·`UuidToEntity`·`NextUuidCounter`까지 복사합니다.
  그러면 복원 후 `EntityId`·세대·`Uuid`가 저장 당시와 같아 Bevy식 엔티티 매핑이 필요 없고, 이후 생성되는 엔티티의 ID·Uuid도 처음 진행과 같아집니다.
- 리소스는 타입 소거(`shared_ptr<void>`)라 자동 복사할 수 없으므로, bevy_ggrs처럼 **스냅샷 대상 리소스를 명시 등록**합니다(`World::RegisterSnapshotResource<T>()`, 복사 함수 저장).
  `GameStepInfo`·`GameModuleContext`처럼 매 틱 새로 넣는 입력·서비스 뷰는 대상이 아닙니다.
- 월드 해시는 방식 B(리플렉션 표준 바이트열)로 계산해 A와 독립적으로 둡니다.
  그래야 A의 복사 버그도 해시 비교에서 드러납니다.

---

## 4. 롤백 넷코드 구조 요약

### 4.1 공통 흐름 [출처]

1. 원격 입력이 없으면 예측 입력으로 그대로 진행합니다.
2. 실제 입력이 도착해 예측과 다르면, 그 프레임의 저장 상태를 불러와 현재 프레임까지 **렌더링 없이** 다시 시뮬레이션합니다.
3. 재시뮬레이션 중 생긴 효과·소리는 롤백이 끝날 때까지 미룹니다(GGPO 가이드).
   예측 진행에서 이미 재생된 소리는 짧게 끊어야 할 수도 있습니다(Infil 글).
4. 지연을 숨기려고 입력 지연 프레임을 함께 씁니다.
   GGPO 가이드는 격투 게임은 1프레임 이하, 보드·퍼즐은 4~5프레임까지 괜찮다고 합니다.
   MKX는 고정 3프레임 지연에 최대 10프레임(약 333ms RTT)까지 롤백했습니다.
5. 비용: MKX는 순진한 첫 구현에서 프레임 비용이 10ms → 30ms 이상으로 늘었고, 재시뮬레이션 틱은 렌더 틱과 같은 로직이라 최적화가 최대 8배 효과를 냈다고 합니다.
   상태 저장을 프레임 중간·끝에 추측적으로 해 두어 롤백 수를 약 30% 줄였습니다.

### 4.2 효과·연출 처리 [출처]

- MKX: 파티클·오디오에 재시뮬레이션 모드 4종(`RESIM_ALWAYS`/`NEVER`/`PREDICTIVE`/`NOT_TRACKED`)을 두고, 대부분의 파티클은 상태가 "대략 같으면" 캐시된 객체를 재사용합니다.
  게임 판정에 쓰이는 상태에는 적용하지 않습니다.
  브루탈리티처럼 카메라가 크게 바뀌는 연출은 롤백될 수 없을 때까지 시작을 막습니다.
- Quantum: 화면은 예측 프레임을, 되돌려지면 안 되는 것(UI 확정 결과 등)은 확정 프레임을 읽고, 예측이 틀렸을 때 엔티티 뷰는 틀린 위치에서 고친 위치로 보간합니다.
- Overwatch: 충돌 효과는 싱글턴 컴포넌트 큐에 쌓았다가 프레임당 한 번 처리합니다.

### 4.3 Plana 멀티플레이에 주는 시사점 [추론]

- ROADMAP 멀티플레이는 "서버 권위 + 보행 캐릭터 클라이언트 예측/보정"으로 Overwatch 모델에 가깝습니다.
  이 모델은 전체 월드가 아니라 **로컬 플레이어 관련 상태만** 되감으므로, 리와인드 스냅샷 API가 엔티티 부분 집합 저장을 지원하면 재사용하기 좋습니다.
  Jolt의 `StateRecorderFilter::ShouldSaveBody`가 그 입구입니다.
- 다만 Jolt 바디를 일부만 되감으면 나머지 바디와의 접촉 캐시가 어긋납니다.
  `ShouldRestoreContact`로 접촉 복원을 고를 수 있지만, 일부 되감기의 물리 정확도는 멀티플레이 작업에서 실험으로 판단할 일입니다.
- 서로 다른 플랫폼의 클라이언트와 서버가 물리 스냅샷을 주고받으려면 `CROSS_PLATFORM_DETERMINISTIC=ON`과 양쪽의 같은 BodyID 할당이 필요합니다(2.2, 2.3).

---

## 5. Plana 스냅샷 설계안 [추론]

### 5.1 스냅샷 내용

```
TickSnapshot {
  u64 Tick;
  WorldSnapshot {            // 방식 A
    Slots, FreeIndices, AliveCount, UuidToEntity, NextUuidCounter, DeterministicSeed
    per-pool: CaptureSnapshot()   // 런타임 전용 컴포넌트 포함
    registered resources
  }
  PhysicsSnapshot {
    entity → BodyID 목록 (+ 차량 섀시 BodyID, 래그돌 파츠 BodyID)
    StateRecorderImpl joltState   // PhysicsSystem::SaveState(All)
    per CharacterVirtual: CharacterVirtual::SaveState
    StepsExecuted, LastFixedDeltaSeconds
  }
  GameModuleState (IGameModule::SaveState JSON, 바뀐 경우만)
}
InputLog: tick → InputFrame (링 버퍼)
```

### 5.2 복원 절차

1. 월드 복원: 할당기·풀·리소스를 스냅샷으로 교체합니다.
2. 물리 바디 집합 맞추기: 스냅샷의 entity→BodyID 목록과 현재 `BodiesByEntity`를 비교해,
   - 스냅샷 이후 생긴 바디는 제거합니다.
   - 스냅샷 이후 사라진 바디는 **`CreateBodyWithID`로 같은 BodyID에** 다시 만듭니다(설정은 복원된 컴포넌트에서).
   - 동기화가 형태·레이어 변경 때 바디를 다시 만드는 경로(`PhysicsWorld.cpp`의 rebuild)도 BodyID가 바뀌므로 같은 방식이 필요합니다.
   - 차량 제약·래그돌도 같은 순서로 맞춥니다.
     제약 순서가 바뀔 수 있으면 `Constraints` 플래그를 빼고 제약별 `SaveState`로 저장합니다.
3. `PhysicsSystem::RestoreState` → 각 `CharacterVirtual::RestoreState`.
4. 마찰·질량 같은 설정값: 복원된 컴포넌트와 `TrackedBodyRecord::SettingsHash`가 다르면 기존 동기화 경로가 다시 적용합니다.
   다만 이것이 처음 진행 때의 호출 순서와 같은지 테스트로 확인해야 합니다.
5. 동기화 기준값 재설정: `TrackedBodyRecord`의 `LastPosition`/`LastRotation`/`LastLinearVelocity`/`LastAngularVelocity`를 복원된 값으로 맞춥니다.
   안 맞추면 다음 동기화가 "컴포넌트가 바뀌었다"고 보고 `SetLinearAndAngularVelocity` + `ActivateBody`를 불러, 잠든 바디를 깨우는 등 처음 진행과 다른 결과가 나옵니다.
6. 서브시스템 캐시(애니메이션 리스·조인트 캐시, 렌더 TAA 히스토리)는 규칙 `ecs-state-placement`에 따라 다시 만듭니다.
   TAA 히스토리는 되감기 직후 한 프레임 리셋합니다.

### 5.3 재시뮬레이션 중 부수 출력

ROADMAP의 `GameStepInfo` 재시뮬레이션 플래그 방식을 유지합니다.
사례에서 가져올 추가 규칙:
- 효과음·디버그 드로우·로그는 재시뮬레이션 마지막 틱 뒤에 한 번만 냅니다(GGPO 규칙).
- 게임 모듈 시스템이 이 플래그를 보고 분기하면 시뮬레이션 결과가 달라질 수 있으므로, 플래그는 **출력에만** 쓰고 상태 갱신에는 쓰지 않는다는 규칙을 AGENTS.md에 적습니다.
- 멀티플레이에서는 MKX의 Recreatables처럼 "같은 원인에서 다시 만들어진 효과는 재사용"하는 키(틱 + 엔티티 + 이벤트 종류)를 오디오 이벤트에 붙이는 것이 좋습니다.

### 5.4 검증

- **Jolt 단독**: `StateRecorderImpl`로 저장 → 1스텝 → 복원 → 같은 스텝 → `IsEqual`.
  실패 시 `SetValidating(true)`로 어긋난 바이트를 찾습니다.
- **월드 Sync Test**: GGPO SyncTest처럼 매 틱 N틱(예: 1, 7, 29) 되감아 다시 돌리고 월드 해시(방식 B) + Jolt 상태를 비교합니다.
  ROADMAP의 "스냅샷 → N틱 → 복원 → N틱" 테스트를 매 틱 반복하는 형태라 어긋나기 시작한 틱과 시스템을 바로 알 수 있습니다.
- **스레드 수**: 같은 테스트를 Jolt·`core::JobPool` 스레드 1개와 여러 개로 돌려 해시를 비교합니다(2.3의 미확인 사항).
- **바디 생성·제거 구간**: 되감는 구간 안에서 엔티티 생성·삭제, 래그돌 전환, 차량 승하차, 콜라이더 형태 변경이 일어나는 시나리오를 넣습니다.

### 5.5 비용 추정

측정 전 추정치입니다.
- Jolt 바디 상태는 바디당 위치(double 3개)·회전·선/각속도·슬립 관련 값 정도로 수백 바이트 미만, 바디 수백 개면 수십~100KB대, 접촉 캐시를 더해도 1MB 목표 안에 들 것으로 봅니다.
- 컴포넌트 풀은 `std::string` 경로 필드가 많은 애니메이션 컴포넌트가 크기와 복사 시간을 주로 차지할 것입니다. 1MB를 넘으면 경로 문자열을 에셋 핸들로 바꾸거나 런타임에 바뀌지 않는 컴포넌트를 키프레임 간 공유(쓰기 시 복사)하는 것이 첫 번째 대응입니다.
- 50ms 이동 목표는 "복원 + 최대 29틱 재시뮬레이션"이므로 렌더 없는 틱 하나가 약 1.5ms 이하여야 합니다.
  현재 Headless 틱 비용을 먼저 재고, 넘으면 키프레임 간격을 줄입니다(15틱이면 재시뮬레이션 최대 14틱).

---

## 6. 아직 확인하지 못한 것

- Jolt가 스레드 수와 무관하게 같은 결과를 낸다는 명시적 문장(2.3).
- `Ragdoll`이 `PhysicsSystem::SaveState`에 완전히 포함되는지.
  래그돌은 바디와 제약의 묶음이라 포함될 것으로 보지만(추론), 래그돌 제약 추가 순서는 확인이 필요합니다.
- Rocket League의 물리 롤백 방식(3.1).
- bevy_ggrs가 보관하는 스냅샷 수와 Quantum의 프레임 보관 수.
- Plana 현재 씬의 실제 스냅샷 크기와 Headless 틱 비용(5.5).

---

## 7. ROADMAP 리와인드에 반영을 제안하는 항목

1번은 ROADMAP에 반영했습니다(기존 문장이 Jolt 동작과 맞지 않았음). 2~7번은 반영하지 않았습니다.
빠뜨려도 리와인드 테스트(첫 복원 실패, 월드 해시 불일치)에서 드러나므로, 구현할 때 이 목록을 참고하면 됩니다.

1. **BodyID 보존**: "물리 바디를 월드 기준으로 다시 만든 뒤 Jolt 상태 복원" → "스냅샷에 엔티티→BodyID를 함께 저장하고, 다시 만드는 바디는 `CreateBodyWithID`로 같은 ID에 만든 뒤 Jolt 상태 복원(Jolt `RestoreState`는 바디 수·ID가 다르면 실패)".
2. **캐릭터 별도 저장**: "`CharacterVirtual`은 `PhysicsSystem::SaveState`에 포함되지 않으므로 캐릭터별 `SaveState`를 함께 저장".
3. **제약 순서**: 차량·래그돌 제약 추가 순서를 `EntityId` 순으로 고정하거나, 제약별 `SaveState`를 따로 저장.
4. **동기화 기준값 재설정**: 복원 후 물리 동기화 기준값(`Last*`)을 복원 값으로 맞춰, 불필요한 `ActivateBody`를 막음.
5. **Sync Test형 CI**: 월드 해시 테스트를 "매 틱 N틱 되감아 재실행"으로 강화하고, Jolt 검증 모드(`SetValidating`)로 어긋난 바이트를 보고.
6. **리소스 명시 등록**: 스냅샷 대상 World 리소스를 등록제로.
7. **멀티플레이 메모**: 크로스 플랫폼 멀티플레이는 Jolt `CROSS_PLATFORM_DETERMINISTIC=ON`과 앱 쪽 부동소수점 설정(`/fp:precise` 등)이 전제.

---

## 8. 출처

Jolt Physics (v5.7.0 소스는 태그 `v5.7.0`에서 직접 확인)
- [Architecture.md — Deterministic Simulation, Rolling Back a Simulation, Being Sloppy While Still Being Deterministic](https://github.com/jrouwe/JoltPhysics/blob/v5.7.0/Docs/Architecture.md)
- [PhysicsSystem.cpp — SaveState/RestoreState](https://github.com/jrouwe/JoltPhysics/blob/v5.7.0/Jolt/Physics/PhysicsSystem.cpp)
- [BodyManager.cpp — 바디 수·ID 검사](https://github.com/jrouwe/JoltPhysics/blob/v5.7.0/Jolt/Physics/Body/BodyManager.cpp)
- [VehicleConstraint.cpp — SaveState](https://github.com/jrouwe/JoltPhysics/blob/v5.7.0/Jolt/Physics/Vehicle/VehicleConstraint.cpp)
- [CharacterVirtual.h — SaveState 주석](https://github.com/jrouwe/JoltPhysics/blob/v5.7.0/Jolt/Physics/Character/CharacterVirtual.h)
- [StateRecorderImpl.h](https://github.com/jrouwe/JoltPhysics/blob/v5.7.0/Jolt/Physics/StateRecorderImpl.h)
- [StateRecorder 클래스 문서](https://jrouwe.github.io/JoltPhysics/class_state_recorder.html), [StateRecorder.h 문서](https://jrouwe.github.io/JoltPhysics/_state_recorder_8h.html)
- [Release Notes](https://jrouwe.github.io/JoltPhysics/md__docs_2_release_notes.html), [Build README](https://raw.githubusercontent.com/jrouwe/JoltPhysics/master/Build/README.md)

롤백 넷코드·ECS 스냅샷
- [GGPO Developer Guide (사본)](https://rust-digger.code-maven.com/src/ggpo-sys-0.1.0/libggpo/doc/DeveloperGuide.md)
- [bevy_ggrs README](https://raw.githubusercontent.com/gschup/bevy_ggrs/main/README.md), [bevy_ggrs 0.22 API 문서](https://docs.rs/bevy_ggrs/latest/bevy_ggrs/)
- [Fortress Rollback architecture](https://wallstop.github.io/fortress-rollback/architecture)
- [Infil, "Netcode [p5]: Fightin' Words" (2019)](https://words.infil.net/w02-netcode-p5.html)
- [GDC Vault: 8 Frames in 16ms (Michael Stallone, 개요만 공개)](https://gdcvault.com/play/1025471/8-Frames-in-16ms-Rollback)
- [Edgegap: MKX & Injustice 2 롤백 정리 (2차 자료)](https://edgegap.com/blog/game-backend-deep-dive-mortal-kombat-x-injustice-2-rollback)
- [Edgegap: Overwatch 넷코드 정리 (2차 자료)](https://edgegap.com/blog/game-backend-deep-dive-overwatch-2016-netcode-architecture-rollback)
- [Photon Quantum 3: Frames](https://doc.photonengine.com/quantum/v3/manual/frames), [Mispredictions and Entity Views](https://doc.photonengine.com/quantum/v3/concepts-and-patterns/mispredictions-and-entity-views)
