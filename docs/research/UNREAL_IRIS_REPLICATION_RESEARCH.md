# Unreal Iris 리플리케이션 조사

기준: PlanaEngine `main` 5fb572e(C++로 만들던 때), Unreal Engine 5.9 공개 문서 · 대상: [ROADMAP.md](../ROADMAP.md)의 `plana::net`(Stage 7 멀티플레이 슈터, Stage 10 GTA, Stage 11 MMO)

이 문서는 조사 결과이고 설계 결정이 아닙니다.

표기:
- **[출처]** 공개 문서, 발표, 포럼, 블로그에서 확인한 사실. 9장에 링크가 있습니다.
- **[코드]** 이 저장소를 읽고 확인한 사실.
- **[추론]** 위 둘을 바탕으로 한 판단이나 제안.
  측정하지 않았습니다.

Unreal 소스는 읽지 않았습니다.
Epic EULA가 걸린 코드를 저장소로 옮길 여지를 없애려고 공개 자료만 썼고, 그래서 내부 구현을 확인하지 못한 부분은 8장에 모았습니다.

---

## 0. 요약

1. **Iris는 서버 상태를 여러 클라이언트에 싸게 보내는 계층입니다.**
   클라이언트 예측과 보정은 Iris가 아니라 이동 컴포넌트와 Network Prediction이 맡습니다.
   조작의 손맛은 Iris에서 배울 수 없습니다.
2. **핵심 아이디어는 "한 번 양자화하고 모든 연결이 나눠 쓴다"입니다.**
   게임 객체를 읽는 일은 틱마다 한 번이고, 연결마다 하는 일은 양자화된 복사본만 봅니다.
   사람이 한곳에 몰릴수록 이득이 큽니다.
3. **Plana는 이 구조에 맞는 바탕을 이미 갖고 있습니다.**
   상태가 컴포넌트에만 있고, 필드 리플렉션과 `Uuid`가 있습니다.
   없는 것은 이진 양자화, 복제 필드 표시, 변경 마스크입니다.
4. **그대로 가져오지 않을 것은 두 가지입니다.**
   개발자가 "바뀌었다"고 직접 알리는 Push Model과, 타입마다 손으로 짜는 `NetSerializer`입니다.
   둘 다 빠뜨리거나 틀려도 컴파일이 됩니다.
5. **Stage 7에는 작게 시작합니다.**
   양자화 복사본, 변경 마스크, 전송 기록, `NetId`까지만 만들고, 필터·우선순위·기준선 델타 압축은 Stage 10에서 필요를 잰 뒤 넣는 편이 맞습니다.

---

## 1. Iris의 상태

| 항목 | 내용 |
| --- | --- |
| 도입 | UE 5.1부터 들어 있고, 5.7에서 Experimental → Beta [출처: E8, B5] |
| 완성도 | Epic Japan 발표는 "UE 5.8에서 Production Ready"라고 하지만, 5.9 공식 문서 페이지에는 아직 Experimental 경고가 남아 있음 [출처: E1, E7] |
| 기본값 | 선택 사항. 공개 문서의 `net.Iris.UseIrisReplication` 기본값은 0 [출처: E6] |
| 기존 방식 | 5.7 시점의 Epic 답변으로는 기존 리플리케이션과 Replication Graph를 없앨 계획이 없음 [출처: E8] |
| 배경 | 서버 하나에 최대 100명인 포트나이트 배틀로얄의 경험으로 설계 [출처: E1] |

공식 자료끼리 완성도 표기가 다릅니다.
발표가 더 구체적이라 5.8부터 Production Ready로 보는 쪽이 맞아 보이지만, 문서가 갱신되기 전이라 단정하지 않습니다 [추론].

## 2. 왜 새로 만들었나

기존 리플리케이션은 연결마다 액터를 돌면서 관련성, 우선순위, 값 비교, 직렬화를 합니다.
Epic은 연결 수에 비례해 일이 늘고, 상태가 채널과 연결에 흩어져 병렬화가 어렵고, 가상 함수 호출이 많다는 점을 한계로 듭니다 [출처: E7].

| | 기존 방식 | Iris |
| --- | --- | --- |
| 비싼 일의 횟수 | 객체 × 연결 | 객체당 한 번, 결과를 연결들이 공유 |
| 전송 단계가 읽는 것 | 살아 있는 액터 | 양자화된 복사본만 |
| 관련성 | 액터의 가상 함수, Replication Graph | 필터 |
| 우선순위 | `NetPriority` × 거리 등 | 1.0을 넘으면 보내는 누적값 |
| 게임 코드와의 연결 | 직접 | `ReplicationBridge`만 거침 |

## 3. 구조

```mermaid
flowchart LR
    Game["게임 객체"] -->|"바뀐 것만 양자화"| Copy["양자화 복사본<br/>+ 변경 마스크"]
    Copy --> Filter["필터<br/>누구에게"]
    Filter --> Priority["우선순위<br/>무엇부터"]
    Priority --> Writer["연결별 Writer<br/>패킷 채우기"]
    Writer --> Record["전송 기록"]
    Record -->|"도착 또는 유실 통지"| Writer
    Writer --> Reader["클라이언트 Reader"]
    Reader -->|"역양자화 후 적용"| Client["클라이언트 객체"]
```

### 3.1 용어 [출처: E1, E2, E5]

| Iris 용어 | 하는 일 | Plana에서 가까운 것 [추론] |
| --- | --- | --- |
| Net Object | 복제되는 객체의 네트워크 쪽 표현 | 복제되는 엔티티 |
| `NetRefHandle` | 서버와 클라이언트가 함께 쓰는 객체 ID | 예정된 `NetId` |
| Replication State | 복제할 데이터 묶음 | 컴포넌트 |
| State Descriptor | 묶음의 메모리 배치와 멤버별 직렬화 방법 | `core::TypeDescriptor` |
| Replication Protocol | 객체 타입 하나의 State 목록, 인스턴스들이 공유 | 엔티티의 복제 컴포넌트 목록 |
| Replication Fragment | State와 게임 객체를 잇는 어댑터 | 필요 없음. 컴포넌트 풀에서 바로 읽음 |
| Replication Bridge | 객체를 등록하고, 받는 쪽에서 만들고 지움 | 프리팹 스폰과 `world::Commands` |
| Net Token | 문자열 같은 값을 짧은 번호로 바꿔 보냄 | `StringId`, 프리팹 경로용 번호 표 |
| Net Blob | 객체에 붙여 보내는 데이터. RPC가 이것 | 메시지 |
| Data Stream | 패킷 안의 통로. 종류마다 전달 보장이 다름 | `plana::net`의 채널 |

### 3.2 보내기 [출처: E2]

1. **보내기 전 갱신**: 게임 데이터를 읽는 유일한 단계입니다.
   필요하면 폴링하고, 바뀐 상태를 복사·양자화하고, 표시를 지운 뒤 필터와 우선순위를 갱신합니다.
2. **보내기**: 복제 시스템 안의 데이터만 봅니다.
   연결마다 보낼 객체를 우선순위와 의존 관계로 정렬해 패킷에 씁니다.

게임 데이터를 읽는 구간이 끝나면 나머지는 게임과 무관하므로 연결별로 나눠 돌릴 수 있습니다.
외부 팀이 연결별 처리를 병렬화한 사례에서는 50명 테스트의 해당 구간이 약 23 ms에서 8 ms로 줄었습니다 [출처: E9].
다만 델타 압축 기준선 관리와 객체 참조 캐시처럼 연결들이 공유하는 곳에는 잠금이 필요했습니다.

### 3.3 받기 [출처: E2]

도착·유실 통지를 먼저 처리하고 패킷을 읽습니다.
새 객체는 프로토콜을 알아야 나머지를 읽을 수 있어서 바로 만들고, 상태 값은 패킷을 다 읽은 뒤 게임에 적용합니다.

## 4. 핵심 기법

### 4.1 양자화

`NetSerializer`는 타입마다 `Quantize`, `Serialize`, `SerializeDelta`, `Dequantize`, `IsEqual`, `Validate`, `Apply` 등을 갖습니다 [출처: E10].
`Serialize`는 게임 값이 아니라 양자화된 값만 다루고, Epic은 이 분리가 양자화 CPU 비용을 연결마다의 전송에서 떼어 내기 위해서라고 설명합니다 [출처: E11].

- 양자화된 값끼리 비교하므로 눈에 안 띄는 떨림은 전송되지 않습니다 [추론].
- 대가는 복잡도입니다.
  포럼에서 사용자가 너무 복잡하다고 묻고, Epic도 구조체가 바뀌면 커스텀 직렬화를 손으로 맞춰야 한다고 답합니다 [출처: E11].

### 4.2 바뀐 것 찾기

- **Push**: 게임 코드가 바꿀 때마다 표시합니다.
- **Poll**: 표시하지 않는 객체는 정해진 주기로 값을 비교합니다 [출처: E4].

Push가 빠르지만 실수하기 쉽습니다.
흔히 쓰는 `DOREPLIFETIME` 매크로가 Push가 아닌 쪽으로 펼쳐지는 것이 Epic 발표에 함정으로 나옵니다 [출처: E7].

변경 여부는 멤버마다 비트 하나인 **변경 마스크**로 기록합니다.
배열은 63비트 마스크를 원소들이 나눠 써서, 원소가 많으면 안 바뀐 원소도 함께 갑니다 [출처: E7].
원소별로 보내므로 패킷이 유실되면 배열 전체가 한 시점의 값이 아닐 수 있습니다 [출처: E6].

### 4.3 유실 처리

연결마다 어느 패킷에 무엇을 실었는지 기록해 두고, 도착하거나 유실됐다는 통지로 처리합니다 [출처: E5].

같은 계열의 오래된 설계인 Tribes/OpenTNL은 유실된 상태를 더 새 패킷이 이미 갱신하지 않았을 때만 다시 보냅니다 [출처: R1].
Iris도 변경 마스크와 전송 기록이 있으니 "옛 패킷을 다시 보내기"가 아니라 "최신 값을 다시 보내기"로 보입니다 [추론].

### 4.4 델타 압축 [출처: E6, E7]

- **같은 값**: 안 바뀐 값은 1비트로 줄입니다.
- **기준선**: 주기적으로 갱신하는 기준선과의 비트 차이만 보냅니다.
  기준선은 객체마다 최소 60프레임 간격으로 새로 만듭니다.
- 클래스별로 켜고, `Pawn` 계열은 엔진 설정에서 이미 켜져 있습니다.
  설정 구조체의 기본 최대 대상은 2,048개입니다 [출처: B1].

기준선은 메모리와 관리 코드가 듭니다.
연결이 생기기 전에 스폰된 액터에는 델타 압축이 안 걸리는 버그도 있었습니다 [출처: E12].

### 4.5 필터: 누구에게 보낼까 [출처: E3]

| 종류 | 용도 | 비용 |
| --- | --- | --- |
| 소유자 | 주인에게만 | 바뀔 때만 계산 |
| 연결 | 특정 연결만 | 바뀔 때만 계산 |
| 그룹 | 팀, 분대, 스트리밍 레벨 | 바뀔 때만 계산 |
| 동적 | 격자 거리 등 | 매번 모든 대상에 계산 |

동적 필터는 앞의 필터가 막은 것을 되살릴 수 없고, 객체마다 하나만 붙습니다.
격자 필터에는 지나온 칸을 몇 프레임 더 유지하는 설정(`ViewPosRelevancyFrameCount`)이 있어, 경계에서 객체가 생겼다 사라졌다 하지 않게 합니다 [출처: E13].

### 4.6 우선순위: 무엇부터 보낼까 [출처: E14]

객체마다 우선순위를 틱마다 더하고, 1.0 이상이면 보낼 후보가 되며, 보내면 0으로 돌아갑니다.
0.2인 객체는 대략 다섯 틱에 한 번 갑니다.
기본값은 시점에서 10 m 안이 1.0, 50 m까지 0.2로 줄고, 그 밖은 0.1입니다(Unreal 단위 1,000과 5,000을 미터로 바꾼 값).

먼 객체도 굶지 않고, 갱신 빈도가 거리에 따라 자연스럽게 떨어집니다.

### 4.7 RPC와 순서

RPC는 객체에 붙는 Net Blob입니다.
기존 방식과 처리 순서와 시점이 달라질 수 있고, 신뢰성 RPC를 `OnRep` 앞에서 돌릴지 정하는 설정이 따로 있습니다 [출처: E6, E7].
상태와 이벤트가 다른 길로 가면 둘 사이의 순서가 계약이 된다는 뜻입니다 [추론].

부모와 자식의 생성 순서도 같은 문제입니다.
자식 객체가 부모보다 먼저 도착해 생성에 실패하고 그 액터의 복제가 꺼진 사례가 있고, 알려진 문제라는 답변이 달렸습니다 [출처: E15].

## 5. 측정값

모두 제3자의 시험이고 조건이 달라 서로 비교할 수 없습니다.

| 시험 | 조건 | 기존 | Iris |
| --- | --- | --- | --- |
| bokjan [출처: B2] | UE 5.3.2, 100명 밀집, 서버 틱 | 64.8 ms | 14.1 ms |
| 같음 | 100명 분산, 서버 틱 | 11.8 ms | 11.9 ms |
| BorMor [출처: B3] | UE 5.7 Preview, 100명, 2 vCPU, 서버 틱 | 83.9 ms | 60.1 ms |
| 같음 | 연결마다 하던 임시 메모리 할당을 고친 뒤 | | 45.5 ms |

- **밀집하면 크게 이기고, 흩어지면 비슷합니다.**
  공유할 결과가 없으면 이득도 없습니다.
- **고정 비용이 있습니다.**
  보내기 전 갱신은 연결 수와 무관하게 듭니다.
- **객체 수로 잡은 버퍼가 함정입니다.**
  BorMor 시험에서는 틱마다 객체 최대 수(65,535)만큼의 버퍼를 연결 수만큼 할당했고, 별도 시험에서 최대 객체 수를 늘리자 빈 자리만으로도 메모리와 CPU가 크게 늘었습니다 [출처: B1, B3].

## 6. 다른 ECS 엔진과 비교

| | Iris | Unity Netcode for Entities | bevy_replicon |
| --- | --- | --- | --- |
| 단위 | 객체 | 청크 단위로 고르고 고스트를 보냄 | 엔티티와 컴포넌트 |
| 직렬화 공유 | 양자화를 항상 한 번 | 기본은 연결마다. 고스트별로 미리 직렬화를 켬 | 확인하지 못함 |
| 바뀐 것 찾기 | Push 또는 Poll | 확인하지 못함 | Bevy 변경 감지 |
| 우선순위 | 누적값이 1.0을 넘으면 | 중요도 × 안 보낸 틱 수 | 엔티티별 전송 빈도 |
| 보장 | 통로마다 다름 | 틱마다 스냅샷 하나, 넘치면 일부만 | 생성·삭제·메시지는 서버 순서, 값 변경은 늦을 수 있음 |
| 버전 맞춤 | 확인하지 못함 | 확인하지 못함 | 프로토콜 해시가 같아야 접속 승인 |

[출처: R2, R3, R4]

세 가지 모두 서버 권위 상태 동기화이고, 엔티티마다 보내는 빈도를 다르게 하는 장치를 둡니다.
Plana의 방향도 여기에 있습니다.

## 7. Plana에 주는 시사점 [추론]

### 7.1 이미 맞는 것 [코드]

| Iris가 필요로 하는 것 | Plana의 현재 |
| --- | --- |
| 상태가 게임 객체의 숨은 곳에 없을 것 | 다음 틱이 읽는 상태는 컴포넌트와 게임 리소스에만 있음 (`ecs-state-placement`) |
| 전송 시점이 분명할 것 | 고정 틱 단계가 `StateTransition`에서 끝나므로 그 뒤가 읽을 자리 |
| 타입 정보 | `TypeDescriptor`, `FieldDescriptor`. 범위(`Range`)도 있어 비트 수를 정하는 데 쓸 수 있음 |
| 프로세스 밖에서 쓰는 ID | `Uuid`, `World::FindEntityByUuid`, 피어별로 나눌 수 있는 `World::SetLocalPeer` |
| 받는 쪽의 객체 생성 | 실행 중 엔티티는 프리팹으로만 만드므로 프리팹 번호와 바뀐 값이면 충분 |
| 순간 이동 구분 | `TransformComponent::TeleportSerial`을 함께 보내면 보간을 끊을 때를 알 수 있음 |

### 7.2 없는 것 [코드]

- **이진 형식**: `FieldDescriptor`는 JSON으로만 읽고 씁니다.
  틱마다 쓰기에는 느리고 큽니다.
- **복제 표시**: `FieldFlags`에는 `Transient`, `ReadOnly`, `Required`뿐입니다.
  저장할 값과 복제할 값은 다르므로 `Transient`를 대신 쓰면 안 됩니다.
- **변경 감지**: `WriteByValue` 컴포넌트만 `Set`으로 바뀌고 나머지는 참조로 바로 고칩니다.
- **짧은 ID**: `Uuid`는 16바이트라 매번 보내기에 큽니다.
- **전송 계층**: `plana::net` 모듈이 없습니다.

`World::Snapshot`은 메모리 안에서 되감는 통째 복사이지 전송 형식이 아닙니다.
복제에 쓰지 않고 클라이언트의 예측 보정에만 씁니다.

### 7.3 가져올 것

1. **양자화 복사본 하나**: 틱 끝에 복제 컴포넌트를 한 번 양자화해 `plana::net`이 갖고, 연결별 코드는 이 복사본만 봅니다.
   `World`를 읽는 곳이 한 함수로 모입니다.
2. **변경 마스크와 전송 기록**: 유실되면 옛 패킷이 아니라 최신 값을 다시 보냅니다.
   단순하고 지연에도 강합니다.
3. **`Uuid`는 처음 한 번, 그 뒤로는 `NetId`**: 엔티티를 처음 알릴 때만 `Uuid`와 짝을 보냅니다.
   문자열과 프리팹 경로도 Net Token처럼 번호로 바꿉니다.
4. **생성은 부모 먼저**: `ChildOf`와 `EntityRef`가 가리키는 엔티티를 먼저 만들고, 아직 없는 참조는 도착할 때까지 비워 둡니다. 4.7의 사례를 피합니다.
5. **우선순위 누적**(Stage 10): 1.0 규칙은 설명하기 쉽고 굶는 객체가 없습니다.
6. **격자 필터 + 유지 시간**(Stage 10): 스트리밍 셀을 그대로 격자로 쓰고, 나간 셀은 잠시 유지합니다.
7. **배열 크기는 살아 있는 수로**: 5장의 함정입니다.
   최대 객체 수 크기의 버퍼를 연결마다 만들지 않습니다.

### 7.4 가져오지 않을 것

1. **Push 표시**: 표시를 빠뜨려도 컴파일되고, 증상은 "가끔 안 맞음"입니다(`no-path-to-mistake`).
   양자화 복사본과 비교하면 게임 코드가 할 일이 없습니다.
   비교 비용이 문제가 되면 블록 단위 변경 버전([Unity ECS 비교](UNITY_ECS_COMPARISON.md) 2.4)으로 건너뛸 것을 고릅니다.
2. **타입마다 짜는 직렬화**: 필드 등록에 정밀도를 적고 코드는 하나만 둡니다.
   예: `.Field(...).Replicated(정밀도)`.
3. **Fragment와 Bridge 계층**: 기존 액터 모델과 호환하려고 있는 층입니다.
   ECS에는 필요 없습니다.
4. **객체에 붙는 범용 RPC**: 클라이언트가 보내는 것은 입력이나 자기 캐릭터의 상태이고, 서버가 보내는 것은 상태와 메시지입니다.
   게임이 임의의 함수를 원격 호출하는 길을 열지 않으면 서버가 검증할 입구도 하나입니다.
5. **두 방식 공존**: Iris의 설정 상당수는 기존 방식과의 호환 때문입니다.
   Plana는 처음부터 한 가지만 둡니다.

### 7.5 Iris에 없어서 따로 정할 것

- **예측과 보정**: 입력에 틱 번호를 붙이고, 서버 상태에도 그 상태가 나온 틱과 마지막으로 처리한 입력 번호를 붙입니다.
- **같은 틱의 묶음**: 우선순위로 나눠 보내면 공과 라켓이 서로 다른 틱의 값일 수 있습니다.
  서로 부딪히는 것들(공과 그 공을 치는 선수)은 한 패킷에 같은 틱으로 보내야 보정이 맞습니다.
- **예측 상태의 정밀도**: 보내는 쪽만 양자화하면 서버와 클라이언트의 시뮬레이션이 갈라집니다.
  Glenn Fiedler는 양쪽 모두 매 스텝 양자화한 상태로 시뮬레이션하라고 권합니다 [출처: R5].
  Plana는 서버 값으로 계속 보정하므로 꼭 필요하지는 않고, 보정이 잦으면 고려합니다.
- **큰 좌표**: `WorldPosition64`는 그대로 양자화하면 큽니다.
  셀 원점 기준으로 보내면 비트가 줄고 정밀도도 일정합니다.
- **보안**: 서버 입력 검증과 패킷 암호화는 복제 형식과 별개로 Stage 11에 있습니다.
  다만 받은 값의 범위 검사는 첫 버전부터 필드의 `Range`로 할 수 있습니다.

### 7.6 Stage별 제안

| Stage | 만들 것 | 아직 만들지 않을 것 |
| --- | --- | --- |
| 7 멀티플레이 슈터 | 양자화 복사본, 변경 마스크, 전송 기록, `NetId`와 번호 표, 복제 타입 해시로 접속 때 버전 확인, 틱 번호가 붙은 상태 | 예측과 보정, 필터, 우선순위, 기준선 델타 압축, 병렬화 |
| 10 GTA | 셀 격자 필터, 소유자·그룹 필터, 우선순위 누적, 먼 객체 비교 주기 줄이기 | 기준선 델타 압축은 대역폭을 재서 넘칠 때만 |
| 11 MMO | 연결별 병렬 전송, 연결당 메모리 상한, 봇 부하 측정 | |

Stage 7에서 필터와 우선순위가 필요 없는 이유는 규모입니다.
플레이어 4명과 적 20명을 60 Hz로 보내면, 하나를 200비트로 잡아 연결 하나에 약 288 kbit/s입니다(헤더 제외, 적 수를 가정한 추정).

첫 버전에서 바꾸기 비싼 것은 세 가지라 처음부터 맞추는 편이 좋습니다.

- 연결별 코드가 `World`를 읽지 않는 경계
- 복제할 필드를 등록에 적는 방식
- 상태에 틱 번호를 붙이는 것

나머지는 이 경계 뒤에서 하나씩 넣을 수 있습니다.

### 7.7 시험 방법

- 인메모리 루프백에 지연·유실·순서 바뀜을 시드로 넣고, 전송이 멎은 뒤 서버와 클라이언트의 양자화 복사본이 같은지 비교합니다.
- 연결이 생기기 전에 스폰된 엔티티, 부모보다 자식이 먼저 바뀐 경우, 보내는 중 삭제된 엔티티를 고정 시험으로 둡니다.
  앞의 둘은 Iris에서 실제로 문제가 된 경우입니다.
- 엔티티 수와 연결 수를 따로 늘려, 연결이 늘 때 양자화 시간이 그대로인지 확인합니다.

---

## 8. 확인하지 못한 것

- `ReplicationWriter`의 정확한 재전송 규칙과 상태 전이. 4.3의 추론은 용어집과 다른 엔진의 설계에서 나왔습니다.
- 기준선의 확인 응답과 폐기 규칙, 메모리 사용량.
- 5.8 릴리스 노트의 Iris 항목.
  페이지 본문을 읽지 못해 완성도는 Epic Japan 발표에 기댔습니다.
- Epic이 직접 낸 성능 수치. 5장은 모두 제3자 시험입니다.
- Plana에서 전체 비교 방식의 실제 비용.
  Stage 7에서 재야 합니다.

## 9. 출처

Epic 공식 자료와 포럼
- **E1** [Introduction to Iris](https://dev.epicgames.com/documentation/en-us/unreal-engine/introduction-to-iris-in-unreal-engine)
- **E2** [Components of Iris](https://dev.epicgames.com/documentation/unreal-engine/components-of-iris-in-unreal-engine)
- **E3** [Iris Filtering](https://dev.epicgames.com/documentation/unreal-engine/iris-filtering-in-unreal-engine)
- **E4** [Migrate to Iris](https://dev.epicgames.com/documentation/en-us/unreal-engine/migrate-to-iris-in-unreal-engine)
- **E5** [Glossary of Iris Terms](https://dev.epicgames.com/documentation/en-us/unreal-engine/glossary-of-iris-terms-in-unreal-engine)
- **E6** [Console Commands for Network Debugging](https://dev.epicgames.com/documentation/en-us/unreal-engine/console-commands-for-network-debugging-in-unreal-engine) (`net.Iris.*`의 설명과 기본값)
- **E7** [Iris And Mover Networking, Epic Games Japan, Tokyo DevDays 26 (일본어)](https://www.docswell.com/s/EpicGamesJapan/KR8M99-DayDays26-Iris-And-Mover-Networking)
- **E8** [포럼: 5.7 Iris Strategy](https://forums.unrealengine.com/t/5-7-iris-strategy/2699685)
- **E9** [포럼: Parallel Client Ticking](https://forums.unrealengine.com/t/iris-request-to-contribute-parallel-client-ticking/2682260)
- **E10** [API: FNetSerializer](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/IrisCore/FNetSerializer?lang=en-US)
- **E11** [포럼: Why are NetSerializers so complex?](https://forums.unrealengine.com/t/iris-why-are-netserializers-so-complex/2585061)
- **E12** [포럼: 연결 전에 스폰된 액터의 델타 압축](https://forums.unrealengine.com/t/iris-actors-placed-or-spawned-in-the-world-before-a-connection-exists-do-not-support-delta-compression/2669588)
- **E13** [API: UNetObjectGridFilterConfig](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/IrisCore/UNetObjectGridFilterConfig?lang=en-US)
- **E14** [Iris Prioritization](https://dev.epicgames.com/documentation/unreal-engine/iris-prioritization-in-unreal-engine)
- **E15** [포럼: Initial SubObject Replication Ordering](https://forums.unrealengine.com/t/iris-initial-subobject-replication-ordering-issue/2733797)

제3자 분석과 시험
- **B1** [BorMor: UObject Replication](https://bormor.dev/posts/iris-uobject-replication/)
- **B2** [bokjan: Unreal Iris Replication 성능 시험 (중국어)](https://bokjan.com/2024/03/unreal-iris-replication-perf-test.html)
- **B3** [BorMor: 100 Players in One Place](https://bormor.dev/posts/iris-one-hundred-players/)
- **B4** [Devtricks: Iris Network Serializers](https://vorixo.github.io/devtricks/iris-netserializers/) (커스텀 직렬화 예제, 더 읽을거리)
- **B5** [StraySpark: Should You Opt In?](https://www.strayspark.studio/blog/iris-replication-unreal-engine-opt-in-2026)

비교한 설계
- **R1** [OpenTNL Fundamentals](https://opentnl.sourceforge.net/doxydocs/fundamentals.html)
- **R2** Unity Netcode for Entities 1.8: [Optimize ghosts](https://docs.unity3d.com/Packages/com.unity.netcode@1.8/manual/optimization/optimize-ghosts.html), [Ghost snapshots](https://docs.unity3d.com/Packages/com.unity.netcode@1.8/manual/ghost-snapshots)
- **R3** [bevy_replicon 0.38 문서](https://docs.rs/bevy_replicon/0.38.0/src/bevy_replicon/lib.rs.html)
- **R4** [bevy_replicon README](https://raw.githubusercontent.com/simgine/bevy_replicon/master/README.md)
- **R5** [Glenn Fiedler: State Synchronization](https://gafferongames.com/post/state_synchronization/)
