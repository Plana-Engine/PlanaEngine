# 장면 저장·복원과 식별자의 암묵적 규칙 검증

대상은 babe30c2f1e68aee1eff82269c69b4e58548bffa의 추적 파일 1,415개다.
Windows x64 Debug에서 엔진과 게임 코드를 수정하지 않고 검증했다.
이 문서는 해당 시점의 연구 기록이며 엔진 규약이나 변경 결정은 별도로 관리한다.
입력이나 술어가 지정되지 않은 ‘모든 규칙’은 유한 목록으로 확정할 수 없다.
예컨대 임의의 참인 명제에 서로 다른 상한 조건을 붙이면 끝없이 다른 명제를 만들 수 있다.
여기서는 저장·복원, 식별자, 이름, 경로에 관해 아래 명제와 입력 집합을 고정했다.
수식으로 전체 입력을 다룬 경우와 현재 데이터에서만 검사한 경우를 구별했다.

## 핵심 결과

| 관측한 현상 | 성립 조건 | 대조군 |
|---|---|---|
| 로드 성공 후 엔티티 누락 | 익명 항목이 먼저 오고 대상 월드에서만 다음 명시 UUID와 충돌 | 배열을 뒤집으면 둘 다 로드 |
| 저장 결과를 재로드할 수 없음 | 일반 엔티티에 ParticleEffect 직접 배치 | 추적 프리팹 138개는 인스턴스로 생성하면 모두 왕복 |
| 일반 태그가 0 UUID로 변경 | 값이 현재 런타임 엔티티의 UUID 표준 문자열과 일치 | 접두 문자를 추가하면 보존 |
| 같은 파일을 적용할수록 엔티티 증가 | 이전 파일 제공, 이름 해석 후에도 UUID 없는 항목 존재 | 서로 다른 이름이면 증가 없음 |
| 필드 조회와 저장이 다른 멤버 선택 | 서로 다른 필드가 같은 JSON 키로 변환 | 추출한 실제 필드명 897개에서는 충돌 없음 |

전체 입력에 대한 증명은 각 함수에 적은 전제 아래에서만 성립한다.
전수 실험은 대상의 생성 규칙과 개수를 함께 적었다.
반례 하나는 보편 명제를 반박하지만 실제 콘텐츠에서의 발생 빈도를 나타내지 않는다.

## 장면 로드에서 성공과 엔티티 수가 어긋나는 반례

**실제 FromJson 호출로 확인했다.**
시드 0으로 만든 새 World에서 SetUuidNamespace(1)을 호출한 후 다음 장면을 읽는다.

```json
{
  "schema_version": 5,
  "entities": [
    {},
    {"name": "reserved", "uuid": "8bccfa16-d701-4c5b-9de9-2f10edec6b7b"}
  ]
}
```

반환값은 성공이지만 GetAliveEntityCount()는 1이고 FindEntityByName("reserved")는 무효다.
배열 순서를 뒤집으면 성공하고 두 엔티티가 모두 존재한다.
시드 0, 기본 네임스페이스 0에서도 명시 UUID를 80bfc3a7-75d2-470d-85fa-e8819a601a21로 바꾸면 순서에 따라 실패 또는 성공한다.

1. engine/world/src/SceneSerializer.cpp 513–547에서 임시 월드는 시드만 복사한다.
   첫 엔티티에 이름과 UUID가 없으므로 기본 네임스페이스 0에서 자동 할당한다.
2. 585–603에서 대상 월드는 Clear 후에도 네임스페이스 1을 유지한다.
   따라서 첫 엔티티가 이번에는 두 번째 항목의 명시 UUID를 먼저 받는다.
3. SpawnWithUuid가 중복을 거부해 무효 엔티티를 반환한다.
   로더가 이 값과 ApplyEntityComponentsJson의 실패를 확인하지 않고 진행한다.
4. 순서를 뒤집으면 명시 UUID부터 등록된다.
   자동 할당이 점유된 값을 건너뛰므로 두 엔티티가 남는다.

**두 항목 모형의 전체 분류.**
빈 항목 한 개와 유효한 명시 UUID U 한 개만 있고 다른 컴포넌트가 없다고 하자.
임시 월드의 첫 자동 UUID를 A, 대상 월드의 첫 자동 UUID를 B라고 한다.
명시 항목이 먼저면 양쪽 모두 점유 값을 건너뛴다.
빈 항목이 먼저이고 U=A이면 임시 월드에서 실패한다.
U≠A이고 U=B이면 검증은 성공하나 명시 항목이 누락된다.
U가 A, B 모두와 다르면 두 항목이 남는다.
시드 0에서 대상 네임스페이스 0과 1, 명시 값 세 가지, 순서 두 가지를 조합한 12건 중 정상 9건, 검증 거부 2건, 성공 후 누락 1건을 확인했다.
세 명시 값은 네임스페이스 0, 1, 2에서 각각 생성한 첫 UUID다.
세 번째 값은 afd86a5c-3d64-44ac-ad4f-26567a3a253b다.

이 사례에는 익명 항목과 명시 UUID가 필요하다.
검사한 저장소 장면과 프리팹에서는 그 조합이 없었으며 엔진 내부에서 SetUuidNamespace를 호출하는 사용처도 찾지 못했다.
개선하려면 명시 UUID를 먼저 예약하고 대상과 동일한 조건에서 한 번만 할당한 결과를 검증과 반영에 함께 사용해야 한다.
반영 중 생성과 컴포넌트 적용에 실패하면 성공으로 보고하지 않아야 한다.

## 1. 일반 문자열 태그도 장면 저장 중 바뀔 수 있다

**실제 저장 결과로 반증.**
엔티티 Saved의 Tag.tag에 런타임 엔티티 Temp의 UUID를 문자열로 넣고 SceneSerializer::ToJson을 호출했다.
입력 29ccce3e-e9f7-4b94-af1a-b0a11381c245가 00000000-0000-0000-0000-000000000000으로 바뀌었다.
Tag는 일반 문자열이다(engine/world/src/Components.cpp 19–25).
대조군으로 일반 단어와 UUID 앞에 x를 붙인 값은 ClearRuntimeLinks에서 보존됐다.

원인은 engine/world/src/SceneSerializer.cpp 108–136, 460–467이다.
런타임 UUID의 표준 문자열 집합을 R이라고 하자.
ClearLinksIn에 도달한 JSON 트리의 문자열 잎 s는 s가 R에 속할 때에만 0 UUID로 대체된다.
코드는 문자열이면 집합 포함 여부만 비교하고 배열 원소와 객체 값에 동일 함수를 재귀 호출한다.
객체 키는 비교 대상이 아니다.
따라서 트리 높이에 대한 귀납으로 **참조가 아닌 문자열이 바뀌는 경우 전체**는 R과 정확히 같은 문자열 값으로 분류된다.
이 결론은 이 함수가 받은 트리에 한정되며 이후 저장 단계의 다른 변환은 별도다.
수정 시 참조 필드 순회와 일반 문자열 처리를 분리하고 같은 값의 참조와 태그를 한 테스트에서 검사할 수 있다.

## 2. 시드와 카운터를 모두 허용하면 UUID마다 원상이 정확히 64개다

**전 범위 증명.** engine/core/src/Uuid.cpp의 FromSeed에서 한 라운드는 (L,R)을 (R,L XOR F(R))로 보낸다.
출력이 (A,B)이면 입력은 (B XOR F(A),A) 하나뿐이다.
F 자체의 역함수는 필요 없다.
네 라운드의 합성도 128비트 전단사다.
마지막에 상위 워드의 비트 12–15를 0100으로, 하위 워드의 비트 62–63을 10으로 덮는다.
그러므로 이 패턴과 다른 출력의 원상은 0개이고 같은 출력은 덮인 비트의 모든 조합 2⁶개를 갖는다.
같은 출력이 되는 필요충분조건은 마스킹 전 두 결과의 나머지 122비트가 같은 것이다.
출력 2¹²²개 각각에 대해 서로 다른 입력의 순서 없는 충돌 쌍은 2,016개다.
고정 시드 하나의 카운터끼리도 충돌한다는 결론은 나오지 않는다.

00000000-0000-4000-8000-000000000000의 원상 64개를 역산한 뒤 실제 FromSeed로 전부 확인했다.
부록 A에 십진수 시드와 카운터를 기록했다.

## 3. 월드의 중복 방지 범위는 현재 월드의 등록 집합이다

engine/world/src/World.cpp 83–98에서 TakeSeededUuid가 반환할 때 해당 UUID는 UuidToEntity에 없다.
반복문 탈출 조건 자체가 이를 보장한다.
SpawnWithUuid도 0 또는 등록된 UUID를 거절한다.
검사와 삽입 사이에 다른 쓰기가 없고 호출이 정상 반환한다는 조건이다.
첫 UUID를 선점한 뒤 자동 생성하면 두 번째 카운터로 넘어가는 것을 확인했다.

반면 Clear는 카운터를 0으로 돌린다.
시드와 네임스페이스를 유지한 상태에서 초기화 전후 첫 UUID가 같았다.
또 유효 시드는 S XOR (N × 0x9E3779B97F4A7C15 mod 2⁶⁴)다.
(S,N)이 (0,0)과 (0x9E3779B97F4A7C15,1)이면 모두 0이다.
두 월드의 첫 UUID가 80bfc3a7-75d2-470d-85fa-e8819a601a21로 같았다.
이 결과는 결정론적 재생과 양립한다.

## 4. UUID의 문자열 왕복과 엔티티 유효성은 별개다

**전 범위 증명.**
ToString은 High, Low 순서로 각 워드의 상위 4비트부터 16개씩 출력한다.
TryParse는 같은 순서로 워드에 4비트씩 밀어 넣는다.
k개를 읽으면 워드의 하위 4k비트가 원래 워드의 상위 4k비트라는 귀납식이 성립한다.
따라서 128비트 전부에서 parse(format(u)) = u다.
허용 문자열은 ASCII 16진수 32자리 또는 여기에 위치 8, 13, 18, 23(0부터 시작)에 하이픈을 넣은 형태다.
대문자와 하이픈 없는 입력은 표준화되므로 반대 방향의 문자열 동일성은 보장되지 않는다.
실패 시 대입문까지 도달하지 않아 출력 인자는 유지된다.
0 UUID도 파싱되지만 IsValid는 거짓이다.
32자리와 36자리 표본 각각에서 모든 위치와 모든 바이트 조합 17,408건을 실행했다.
이 검사는 단일 위치 치환의 전수 검사다.

## 5. 이름을 UUID로 만드는 두 구현과 적용 조건

engine/core/src/Uuid.cpp의 FromName과 scripts/content/entity_uuid.py의 uuid_from_name은 같은 UTF-8 바이트열을 받는 경우 길이와 초기값이 같다.
FNV-1a는 각 바이트마다 같은 XOR과 곱셈을 한다.
보조 워드도 같은 덧셈, XOR, 시프트, 곱셈을 하며 Python의 마스크가 C++ 부호 없는 64비트 연산과 같다.
바이트 인덱스에 대한 귀납으로 두 워드는 항상 같다.
최종 비트 고정과 출력 순서도 같다.
이름 기반 버전 니블은 5이고 시드 기반은 4이므로 이 두 생성법의 출력 집합은 서로소다.
서로 다른 임의 길이 이름이 항상 다른 UUID를 갖는다는 명제는 출력이 2¹²²개뿐이므로 거짓이다.
구체적인 이름 충돌은 이번 표본에서 발견되지 않았다.

SceneSerializer.cpp 373–455에서 UUID가 생략된 엔티티를 이름으로 해석하려면 이름이 비어 있지 않고 문서 내 유일해야 한다.
이름 등장 횟수 0, 1, 2를 직접 검사했다.
Python entity_uuid는 문서의 중복 여부를 받지 않는다.
따라서 이름이 없는 빈 객체에도 값을 계산하는 Python 도우미를 문서 해석기 전체와 동일하게 취급할 수 없다.

## 6. C++ 필드명에서 JSON 키로 가는 함수는 일대일이 아니다

engine/core/src/Reflection.cpp 230–273에서 점은 밑줄로 바뀌고 소문자 다음 대문자 앞에도 밑줄을 넣는다.
FooBar와 Foo.Bar는 모두 foo_bar다.
두 필드를 순서대로 실제 TypeBuilder에 등록하고 first, second를 할당했다.
FindField는 처음 일치한 FooBar를 반환하고 ToJson은 두 번째 값 second를 남겼다.
같은 키를 가진 저장 대상 필드들이 있을 때 마지막 대입이 이기며 조회는 첫 번째 일치를 선택한다.
현재 추출한 서로 다른 필드명 897개에서는 키 충돌이 없었다.
합성 타입의 반례를 현재 게임 데이터 손실로 해석할 근거는 없다.

## 7. 경로 형식 검사는 정규화를 보장하지 않는다

engine/core/src/AssetPath.cpp에서 Prefab은 전용 접두사 세 가지, 접미사 .prefab.json, 중간 부분 길이 1 이상만 검사한 뒤 반환한다.
따라서 game://prefabs/a\b.prefab.json이 통과한다.
다른 16종은 역슬래시가 있으면 거절한다.
17종에 맞는 접미사로 일반 이름, 역슬래시, 상위 디렉터리 표기, 중복 슬래시를 각각 시험했다.
상위 디렉터리 표기와 중복 슬래시는 이 17종의 형식 검사에서 모두 통과했다.
이는 형식 검사 단계만의 결과다.
실제 파일 접근 결과를 뜻하지 않는다.

## 8. 열거자 이름 변환의 경계

engine/core/include/plana/core/EnumNames.h는 Count를 값 목록에서 빼며 이름 조회와 역조회에서도 제외한다.
그 외에는 이 빌드의 magic_enum 탐색 범위인 −128부터 127까지에 의존한다.
engine, games, tools에서 전방 선언 1개를 제외한 enum class 정의 122개, 열거자 818개의 수치와 선언 위치를 집계했다.
정의 안에서 동일 수치에 두 이름이 붙은 사례는 없었다.
다음 네 값은 범위 밖이었으며 실제 EnumName이 빈 이름을, EnumFromName이 빈 optional을 반환했다.

| 타입 | 열거자 | 값 |
|---|---|---:|
| HumanoidBoneId | Invalid | 255 |
| ExpressionPresetId | Invalid | 255 |
| BufferUsage | Indirect | 128 |
| BufferUsage | AccelerationStructureInput | 256 |

대조군 BufferUsage::Storage(8)는 양방향 모두 성공했다.
이 결과는 임의의 열거자가 항상 이름으로 왕복된다는 명제를 반증한다.
Invalid 센티널이나 사용 플래그를 실제로 파일에 쓰는 결함이 있다는 의미는 아니다.

## 9. StringId 값만으로는 텍스트 복원을 보장할 수 없다

StringId.h의 HashOf는 해시만 생성한다.
StringId.cpp의 GetText는 별도 등록 테이블에서 찾는다.
새 프로세스에서 HashOf("AuditUnrecorded_17")의 GetText는 비어 있었다.
FromText로 같은 문자열을 등록한 뒤 기존 ID의 GetText가 원문을 반환했다.
이름 등록을 수행하는 리터럴 연산자와 HashOf 직접 호출은 이 점에서 다르다.

## 10. 단언문의 논리적 실패 조건

부록 B의 조건별 진리표에 84개 호출 위치와 서로 다른 조건식 40개를 수록했다.
최상위 논리곱과 논리합으로 나눈 원자식이 n개이면 0과 1의 곱집합은 가능한 진릿값 2ⁿ개를 빠짐없이 한 번씩 포함한다.
상수 false는 입력이 없는 식으로 한 번 세었다.
조건식별 합계 105개 조합 중 56개가 거짓이다.
같은 식을 쓰는 호출 위치는 묶었다.
실제 상태에서 가능한 조합인지, 모든 실행 경로에서 호출 전제조건을 만족하는지는 이 진리표로 판정할 수 없다.
Assert.h의 매크로 분기에 따라 NDEBUG가 정의되고 PLANA_ENABLE_ASSERTS가 정의되지 않으면 식은 sizeof에 들어가 실행되지 않는다.

## 11. 빈 폴더 하나로 기존 정적 검사가 실패한다

tests/world/TestWorldEcsAndScene.cpp 915–938의 게임 탐색 단계가 통과할 필요충분조건은 games 바로 아래 content 디렉터리를 가진 모든 항목의 이름이 GameModules의 키라는 것이다.
디렉터리 순회가 정상적으로 끝난다는 가정하에 각 대상에 대해 정확히 그 포함 관계를 REQUIRE가 검사한다.
프로젝트 기술 파일의 유무, 디렉터리가 비어 있는지, Git 추적 여부는 검사하지 않는다.
이 결론은 해당 탐색 단계에만 적용된다.

- 기존 환경에서는 등록되지 않은 게임의 content 디렉터리가 있고 세 모듈 목록에 이름이 없어 932행에서 실패했다.
  이 디렉터리는 최초 커밋의 추적 목록에 없다.
- 격리 실험에서는 같은 테스트 소스를 다시 컴파일하고 콘텐츠 루트를 실행 디렉터리에서 결정하는 기존 분기를 사용한다.
  이 실행 파일은 원래 루트에서 같은 실패를 보였고 추적 콘텐츠만 둔 루트에서 26개 단언을 모두 통과했다.
- 그 루트에서 games 아래에 미등록 게임 이름으로 폴더를 만들고 빈 content 하위 폴더를 추가해도 동일한 실패가 재현됐다.
  기존 로컬 폴더를 수정하지 않았다.

검사 시 프로젝트 발견 조건을 실제 게임 프로젝트 등록과 일치시키면 잔여 폴더 때문에 검사가 중단되는 일을 피할 수 있다.

## 12. 테스트 프로세스가 상속한 PowerShell 실행 정책

tests/scripts/test_build_helpers.py 18행은 Windows PowerShell 자식 프로세스에서 scripts/dev/build_helpers.ps1을 불러온다.
현재 기본 정책에서는 스크립트 로딩 시 PSSecurityException이 발생했다.
해당 테스트 1008번을 저장소의 Windows 빌드 명령에 명시된 -ExecutionPolicy Bypass 옵션으로 시작한 프로세스에서 다시 실행하니 하위 테스트 3개가 통과했다.
사용자와 시스템 실행 정책은 변경하지 않았다.

## 13. 일반 엔티티의 입자 효과와 프리팹 인스턴스의 차이

**저장한 장면을 다시 읽을 수 없다는 반례.**
그래픽을 끈 헤드리스 Runtime에서 엔진 컴포넌트를 등록한 새 World 두 개를 준비한다.
이 파일을 첫 월드에 FromJson으로 읽고 ToJson의 결과를 두 번째 월드에서 FromJson으로 읽는다.
시뮬레이션을 한 틱도 돌릴 필요가 없다.

```json
{
  "schema_version": 5,
  "entities": [
    {"name": "Only", "components": {"Transform": {}, "ParticleEffect": {}}}
  ]
}
```

| 첫 입력의 컴포넌트 | 최초 읽기 | 저장 후 읽기 |
|---|---|---|
| Transform | 성공 | 성공 |
| Transform, Camera | 성공 | 성공 |
| Transform, ParticleEffect | 성공 | ParticleEffectRuntime 쓰기 거부 |

실패 입력의 저장 결과는 다음과 같다.

```json
{
  "entities": [
    {"components": {"ParticleEffect": {}, "ParticleEffectRuntime": {}, "Transform": {}}, "name": "Only"}
  ],
  "scene_name": "untitled",
  "schema_version": 5
}
```

1. `engine/world/include/plana/world/World.h`의 RegisterComponent는 RuntimeOf가 있는 타입을 원본 풀의 RuntimeFollowers에 등록한다.
2. `engine/particles/src/ParticleSimulation.cpp` 39–55행은 PlayedSec 필드를 ReadOnly로 표시한다.
   타입 전체에는 MarkRuntimeOnly를 적용하지 않는다.
3. `engine/world/src/World.cpp` 605–618행은 Saved 필터에서 RuntimeOnly 타입을 제외한다.
   타입이 남으면 필드가 비어도 컴포넌트 키가 기록될 수 있다.
4. 같은 파일의 642–660행은 풀에 쓰기 소유자가 있으면 페이로드의 필드를 검사하기 전에 거절한다.
   따라서 빈 객체도 거절한다.

엔진 단독 90개, 1인칭 샘플 92개, 공포 샘플 102개, 3인칭 샘플 94개의 등록 기술자를 순회했다.
이름을 합치면 108종이고 HasWriteOwner가 참이면서 RuntimeOnly가 거짓인 이름은 네 구성 모두 ParticleEffectRuntime 하나였다.
이 둘을 동시에 만족하는 것은 조사한 저장 경로에서의 위험 신호다.
실제 파일로 쓰이는지는 엔티티의 구성과 저장 방식에 달려 있다.

### 전체 추적 콘텐츠에서의 재현 범위

| 입력과 호출 방법 | 건수 | 관측 결과 |
|---|---:|---|
| 장면 문서 전체를 FromJson으로 읽기 | 17 | 모두 초기 로드, 저장 후 재로드, 동일 문서 핫 리로드 성공 |
| 프리팹 라이브러리 Get | 138 | 모두 성공 |
| SpawnPrefabNow로 인스턴스 생성 후 장면에 저장 | 138 | 모두 재로드 성공, 엔티티 수와 재저장 JSON 일치 |
| 프리팹의 원본 JSON을 일반 장면처럼 FromJson에 전달 | 138 | 최초 로드 모두 성공, 재로드 135건 성공, 3건 거부 |

마지막 행에서 실패한 파일은 다음 세 개다.

- `content/prefabs/particle_showcase/effects.prefab.json`
- `games/first_person_sample/content/prefabs/first_person_gun.prefab.json`
- `games/first_person_sample/content/prefabs/impact_debris.prefab.json`

인스턴스 저장은 프리팹 루트와 참조를 기록하고 멤버를 템플릿에서 다시 확장한다.
독립 장면으로 읽는 경로에서는 원본의 일반 엔티티에 생성된 상태까지 직렬화될 수 있다.
두 경로를 구분하지 않으면 프리팹 세 개가 일상적인 사용에서 열리지 않는다고 잘못 해석하게 된다.

## 14. 같은 문서를 반복해 핫 리로드해도 엔티티 수가 늘어날 수 있다

`engine/runtime/src/RuntimeScene.cpp` 775–791행은 직전 장면 텍스트를 파싱할 수 있으면 그 문서를 HotReloadFromJson에 넘긴다.
`engine/world/src/SceneSerializer.cpp` 648–695행에서 이전 항목 인덱스는 유효한 UUID를 가진 항목만 포함한다.
이름 해석 후에도 UUID가 없는 새 항목은 매번 Spawn이 호출된다.
785–799행은 이전 문서가 있으면 그 인덱스에 포함된 기존 엔티티만 삭제 후보로 본다.

최소 예시는 `{"schema_version":5,"entities":[{}]}`이다.
한 번 읽은 뒤 같은 문서를 새 문서와 이전 문서 양쪽으로 넘길 때마다 새 엔티티 하나가 생기며 기존 하나도 남는다.
개수 공식은 독립적인 일반 항목 n개 중 이름 해석 후에도 UUID가 없는 항목이 u개이면 t회 뒤 n + tu개다.
각 회차에 n − u개는 같은 UUID로 찾아가고 u개는 새로 생성하며 이전에 자동 생성한 개체는 이전 문서의 명시 UUID 집합에 들어 있지 않다.
이 귀납식은 생성이 성공하고, 참조·계층·프리팹·다른 시스템의 생명주기 변화나 명시 UUID 충돌이 없는 경우에 적용된다.

실험에서는 일반 항목 2개 외에 별도 SpawnAtRuntime 항목 하나를 추가했다.
이름 형식 3종과 명시 UUID 배치 4종, 이전 문서 유무 2종, 연속 3회로 총 72회의 결과를 확인했다.
명시 UUID는 두 항목에 서로 다른 값을 사용했다.
아래 개수는 저장되는 일반 엔티티만 센 값이다.

| 이름 형식 | 명시 UUID 수 | u | 이전 문서 제공 시 1·2·3회 | 이전 문서 생략 시 1·2·3회 |
|---|---:|---:|---|---|
| 둘 다 이름 없음 또는 같은 이름 | 0 | 2 | 4, 6, 8 | 2, 2, 2 |
| 둘 다 이름 없음 또는 같은 이름 | 1, 어느 위치든 | 1 | 3, 4, 5 | 2, 2, 2 |
| 둘 다 이름 없음 또는 같은 이름 | 2 | 0 | 2, 2, 2 | 2, 2, 2 |
| 서로 다른 비어 있지 않은 이름 | 0, 1 또는 2 | 0 | 2, 2, 2 | 2, 2, 2 |

이전 문서를 주면 별도로 생성한 런타임 엔티티가 유지됐다.
주지 않으면 첫 호출에서 삭제됐다.
이때는 SeenUuids와 인스턴스 멤버 집합에서 빠진 엔티티를 이전 소속과 무관하게 삭제하기 때문이다.
따라서 이전 문서를 생략하는 것은 누적 문제의 일반적인 해결책이 될 수 없다.

필드 차이도 별도로 확인했다.
이름 A의 Tag.tag가 old인 장면을 읽은 뒤 Tag 객체는 유지하고 tag 키만 지웠다.
이전 문서가 있으면 빈 문자열로 돌아갔고 없으면 old가 남았다.
이전 문서가 있어야 빠진 키를 찾아 기본값을 넣는 725–755행의 동작과 일치한다.

## 15. 세 이름으로 만들 수 있는 닫힌 부모 관계 전수 검사

이름 집합은 A, B, C다.
각각 없거나 하나만 존재하며 모든 엔티티는 빈 Transform을 갖는다.
부모는 없거나 같은 문서의 다른 엔티티 한 개다.
자기 자신, 외부 참조, 직접 적은 UUID, 프리팹, 실행 중 변형은 이 모형에서 제외했다.
엔티티 배열의 순서는 구분한다.

| 엔티티 수 | 순서 있는 이름 선택 | 선택당 관계 수 | 전체 | 비순환 | 순환 |
|---:|---:|---:|---:|---:|---:|
| 0 | 1 | 1 | 1 | 1 | 0 |
| 1 | 3 | 1 | 3 | 3 | 0 |
| 2 | 6 | 4 | 24 | 18 | 6 |
| 3 | 6 | 27 | 162 | 96 | 66 |
| 합계 | | | 190 | 118 | 72 |

세 개일 때 각 엔티티는 부모 없음과 다른 둘 중 하나를 선택하므로 27가지다.
길이 2인 순환은 쌍 선택 3가지에 남은 하나의 부모 선택 3가지를 곱한 9가지다.
길이 3인 순환은 두 방향으로 2가지다.
두 경우가 겹치지 않으므로 27 − 9 − 2 = 16가지가 비순환이다.
두 개일 때에는 서로를 부모로 고른 한 경우만 순환이다.

가능한 순열을 모두 만들고 중복된 접두 순열을 제거했다.
각 이름의 상대 부모를 0, 1, 2로 부호화하고, 선택되지 않은 이름을 가리키는 경우를 제외했다.
일반 로드가 허용한 118개 문서를 각각 초기 상태로 삼고 190개 문서를 한 번씩 핫 리로드했다.
매 전환 전에 초기 문서를 다시 로드했고 이전 문서도 넘겼다.

- 118 × 118 = 13,924건은 성공했고 ToJson 결과가 새 월드에 목표 문서만 읽은 결과와 같았다.
- 118 × 72 = 8,496건은 거부됐고 ToJson 결과가 호출 전과 같았다.

비교는 JSON 값의 동등성이다.
내부 EntityId, 풀 배치, 캐시, 비저장 필드까지 같다는 뜻은 아니다.
특히 이전 절의 익명 엔티티가 이 모형에는 없으므로 두 결과는 모순되지 않는다.

## 조사 범위와 재현 절차

- 추출 대상은 engine, games, tools의 추적 C++ 파일 522개에서 정규식으로 읽은 리터럴과 단언문 위치다.
  매크로 확장 결과와 동적으로 생성한 이름까지 포괄하지 않는다.
- 필드명 897개, 단순한 _id 리터럴 27개, 장면·프리팹 이름 463개는 종류별 중복을 제거한 수다.
  각 종류에서 각각 JSON 키, FNV 해시, 이름 기반 UUID 충돌이 없었다.
  대조군과 중복 제거를 포함한 입력 1,385개에서 Python과 C++의 이름 기반 UUID가 일치했다.
- 데이터 검사는 추적 JSON 225개와 객체 5,106개에 대해 파싱과 중복 키를 검사했다.
  장면 17개와 프리팹 138개의 entities 항목 641개 모두 이름을 이용해 UUID를 만들 수 있었고 문서 내 중복이 없었다.
  content와 games의 루트 접두사 문자열 값 731개에서 역슬래시, 빈 구간, 점 하나나 둘로 된 구간은 발견되지 않았다.

## Windows Debug 전체 실행 결과

Windows Debug 빌드 392단계가 끝난 뒤 CTest가 1,042건을 실행하는 데 1,891.60초가 걸렸다.
통과 1,028건, 실패 2건(771, 1008), 건너뜀 12건이다.
317번은 스테이징 콘텐츠 디렉터리가 없었다.
555번, 855–857번, 859–865번은 별도 설정 또는 입력이 필요한 영상·프레임 출력과 동작 품질 측정이다.
실패 두 건의 조건을 바꾼 재검사는 위에 별도로 기록했다.
기존 루트와 기본 정책에서 전체 테스트가 통과했다는 결과는 얻지 못했다.
빌드 스크립트는 CTest 실패 후 종료하므로 이후 로컬 장면 스모크 테스트는 실행되지 않았다.

### 독립 검사의 재현 순서

1. 대상 커밋의 `git ls-tree -r --name-only` 결과에서 확장자가 .scene.json, .prefab.json인 파일을 모은다.
2. RuntimeConfig의 Mode를 Headless, Graphics를 Disabled, EnableHotReload를 false로 설정한다.
3. 문서마다 두 World를 시드 0x5CE4E로 초기화하고 엔진 월드의 CloneRegisteredComponentsTo를 호출한다.
   게임 파일은 game 콘텐츠 루트를 추가하고 UiActionNames 리소스와 해당 게임 모듈의 OnRegisterComponents를 적용한다.
   프리팹 라이브러리에는 그 파일 시스템을 지정한다.
4. 첫 월드에 문서를 FromJson으로 읽은 뒤 ToJson 값을 A라고 한다.
   두 번째 월드에 A를 FromJson으로 읽고 ToJson 결과와 A를 비교한다.
   첫 월드에 원본을 이전과 새 문서 양쪽으로 주어 HotReloadFromJson을 호출하고 다시 A와 비교한다.
5. 각 프리팹은 별도로 Get과 SpawnPrefabNow를 호출한다.
   루트 UUID는 FromName("AuditRoot")로 고정한다.
   인스턴스로 저장한 결과를 다른 월드에서 읽고 재저장한 값과 생존 수를 대조한다.
6. 이름 표본은 점으로 연결된 Field와 EnumField 호출의 영문자·숫자·밑줄·점으로 된 첫 문자열, 역슬래시를 포함하지 않은 단순 _id 리터럴 및 위 문서의 entities 이름이다.
   빈 문자열, 한글, Foo.Bar, FooBar를 대조군으로 추가하고 중복 제거 후 같은 문자열을 두 구현에 넣는다.

장면별 생존 수는 프리팹 멤버를 포함한다.
아래 모든 행은 저장 JSON과 재저장 JSON이 같고 원본 핫 리로드도 성공한 경우다.

| 파일 | 생존 수 |
|---|---:|
| `content/scenes/default_sandbox.scene.json` | 6 |
| `content/scenes/lookdev_day.scene.json` | 10 |
| `content/scenes/lookdev_indoor.scene.json` | 15 |
| `content/scenes/lookdev_materials.scene.json` | 12 |
| `content/scenes/lookdev_night.scene.json` | 12 |
| `content/scenes/particle_showcase.scene.json` | 44 |
| `content/editor/scenes/prefab_thumbnail.scene.json` | 2 |
| `games/first_person_sample/content/scenes/first_person_sample.scene.json` | 56 |
| `games/horror_sample/content/scenes/horror_sample.scene.json` | 144 |
| `games/third_person_sample/content/scenes/third_person_sample.scene.json` | 40 |
| `tests/content/scenes/character_closeup.scene.json` | 8 |
| `tests/content/scenes/humanoid_showcase.scene.json` | 8 |
| `tests/content/scenes/local_lights.scene.json` | 12 |
| `tests/content/scenes/point_shadow.scene.json` | 7 |
| `tests/content/scenes/spot_shadow.scene.json` | 7 |
| `tests/content/scenes/volumetric_beams.scene.json` | 4 |

## 부록 A. 한 출력에 대응하는 입력 64개

마스킹 전 상위 워드에 (i mod 16)을 12비트 왼쪽으로 옮겨 넣고 하위 워드에는 floor(i / 16)을 62비트 왼쪽으로 옮겨 넣는다.
나머지 비트는 전부 0으로 둔다.
FromSeed의 RoundKeys를 역순으로 방문하면서 위의 역변환을 적용한 결과다.
각 행에서 실제 FromSeed를 호출해 00000000-0000-4000-8000-000000000000임을 확인했다.

| i | Seed | Counter |
|---:|---:|---:|
| 0 | 13443089986053715479 | 11074627845739783872 |
| 1 | 11406618373077820882 | 8220847697827546858 |
| 2 | 4347510072909593970 | 13215993147932347156 |
| 3 | 1310750060848036787 | 15337826714480898210 |
| 4 | 10010479532759957616 | 905196685947667962 |
| 5 | 15084586153176119497 | 11753135992569819877 |
| 6 | 14930578360041717796 | 1599168726242113991 |
| 7 | 5595974474574009231 | 8747350136557511631 |
| 8 | 2790531479536705018 | 10884077228720662027 |
| 9 | 2549351180186896958 | 13747016089742813618 |
| 10 | 11037406317394535436 | 5773309222133341471 |
| 11 | 3213885722765597413 | 7564240351856301859 |
| 12 | 5402091705158490474 | 14934522157333682012 |
| 13 | 5104216088834055810 | 4548608251429866317 |
| 14 | 6878403952386736985 | 1682141993259207390 |
| 15 | 18296053290874283273 | 9247542754724868284 |
| 16 | 9137930432254500623 | 1221783875469035693 |
| 17 | 10394162441842814566 | 17891380126809047541 |
| 18 | 538265544965841522 | 1601473437059300404 |
| 19 | 11221951302267351834 | 3915897575753842605 |
| 20 | 12274486492901988362 | 14073083888320512481 |
| 21 | 11385252966871455364 | 12157037013811481610 |
| 22 | 1907023415273446233 | 16780998070653220470 |
| 23 | 16475743267363607170 | 17572833362606537045 |
| 24 | 14489900572063590476 | 10433606488682264809 |
| 25 | 17644964305856246618 | 4987230434331221979 |
| 26 | 7852161083035691138 | 6612598237759167453 |
| 27 | 15854658459498020862 | 5899218746691902916 |
| 28 | 14305552863480551774 | 4751773622459221815 |
| 29 | 12191286388810536081 | 10382986349991179785 |
| 30 | 3549250067715892443 | 12571842139925867786 |
| 31 | 16587066722211310123 | 4154008168118692457 |
| 32 | 1794256775196077584 | 8646754691310686855 |
| 33 | 11851141522873327030 | 8638778291795578371 |
| 34 | 5937137348872102301 | 17853543594136165401 |
| 35 | 12887328379652887738 | 9447729222167149579 |
| 36 | 7212620437753098067 | 3890438246235480573 |
| 37 | 611843233040150123 | 6822780787545311597 |
| 38 | 18318118037594995922 | 17510792752496472066 |
| 39 | 17008694413886087614 | 5411861377817582901 |
| 40 | 9437137132854628926 | 5227164279308415701 |
| 41 | 11735439748022943840 | 8664816011688456400 |
| 42 | 8851952260777631668 | 13580604353247135800 |
| 43 | 7700433609329534159 | 12561838584893026089 |
| 44 | 7666548326090947057 | 15804965141050679438 |
| 45 | 8897235998478205696 | 10934084795027698347 |
| 46 | 17089466782758563726 | 10957571828259286242 |
| 47 | 1259335120079030011 | 6693563923315165293 |
| 48 | 3477180371213469266 | 11003838421546683327 |
| 49 | 18313348338662847317 | 6217397106966433163 |
| 50 | 13691000914845368472 | 15541577798004343480 |
| 51 | 17675901966473888839 | 11669308543758678114 |
| 52 | 8045064329886803967 | 5209968701082850956 |
| 53 | 5941983965465949921 | 14762940457381763306 |
| 54 | 12495047146951119730 | 12077864494897680824 |
| 55 | 1384660360039014670 | 11148783498804831457 |
| 56 | 5038244562513824762 | 3688595537766010697 |
| 57 | 15153658946457536115 | 7395980575640509213 |
| 58 | 1372889275495089420 | 8715688772294675242 |
| 59 | 7739106516045229625 | 8352158653416270638 |
| 60 | 15685421487856099156 | 14027371929909028613 |
| 61 | 4054509759502709207 | 11781047551445725741 |
| 62 | 2658770698782676790 | 10100803672451718110 |
| 63 | 7460494427166119267 | 900928705015902369 |

## 부록 B. 단언문 84곳의 논리적 실패 조합

조건식의 최상위 논리 연산자로 나눈 항을 왼쪽부터 읽는다.
예를 들어 `X && Y`에서 01은 X 거짓, Y 참이다.
단락 평가로 읽지 않는 항은 양쪽 값을 모두 표기했다.
단항 부정은 해당 항에 포함한다.
동일한 파일과 행 번호는 최초 커밋 기준이다.

| 조건식 | 실패 조합 | 위치 |
|---|---|---|
| `!ByName.contains(NameId)` | 0 | World.h L869 |
| `!Descriptor.Fields.empty()` | 0 | Reflection.h L963, Reflection.h L971 |
| `!Descriptor.Fields.empty() && DragStep > 0.0` | 00, 01, 10 | Reflection.h L906 |
| `!Last.HasRange()` | 0 | Reflection.h L982 |
| `!OwnedComponent<ComponentType> \|\| RuntimeComponent<ComponentType> \|\| Descriptor.Name.starts_with("Global")` | 000 | World.h L191 |
| `!PoolsByName.contains(NameId)` | 0 | World.h L182 |
| `ActiveIterationLocks == 0` | 0 | ComponentPool.h L164, ComponentPool.h L235, ComponentPool.h L263 |
| `ActiveIterationLocks > 0` | 0 | ComponentPool.h L273 |
| `Buffer.IsValid() && Buffer.Index < Graph.Buffers.size()` | 00, 01, 10 | RenderGraph.cpp L181, RenderGraph.cpp L201 |
| `Compiled` | 0 | RenderGraph.cpp L722 |
| `DepthSlot != nullptr` | 0 | CommandList.cpp L175 |
| `Descriptor.Name == std::string_view(ResourceType::ResourceName)` | 0 | World.h L383 |
| `Descriptor.Name.ends_with("Runtime") == RuntimeComponent<ComponentType>` | 0 | World.h L186 |
| `Destination != nullptr` | 0 | CommandList.cpp L497 |
| `Entity.IsValid()` | 0 | ComponentPool.h L158 |
| `EventQueues.contains(std::type_index(typeid(MessageType)))` | 0 | World.h L509 |
| `Field.Flags == FieldFlags::None` | 0 | Reflection.h L916 |
| `IkEnabled.size() == Rig.IkChains.size()` | 0 | MmdRigSolver.cpp L228 |
| `IndirectSlot != nullptr` | 0 | CommandList.cpp L425 |
| `IndirectSlot != nullptr && CountSlot != nullptr` | 00, 01, 10 | CommandList.cpp L461 |
| `IsAlive(Entity)` | 0 | World.h L744 |
| `IsNull()` | 0 | Json.cpp L344, Json.cpp L352 |
| `IsValid()` | 0 | AccelerationStructures.cpp L298, AccelerationStructures.cpp L327, CommandList.cpp L19, CommandList.cpp L139, CommandList.cpp L218, CommandList.cpp L224, CommandList.cpp L249, CommandList.cpp L274, CommandList.cpp L290, CommandList.cpp L315, CommandList.cpp L340, CommandList.cpp L353, CommandList.cpp L364, CommandList.cpp L391, CommandList.cpp L406, CommandList.cpp L412, CommandList.cpp L418, CommandList.cpp L453, CommandList.cpp L482, CommandList.cpp L491, CommandList.cpp L511, CommandList.cpp L544, CommandList.cpp L584, CommandList.cpp L622 |
| `IterationLockDepth == 0` | 0 | World.cpp L132, World.cpp L213, World.cpp L432 |
| `Known.contains(Name)` | 0 | InputActionMap.cpp L416 |
| `Last.Kind == FieldKind::String` | 0 | Reflection.h L870 |
| `Last.SupportsRange()` | 0 | Reflection.h L976 |
| `LockedWorld.IterationLockDepth > 0` | 0 | World.cpp L1017 |
| `Min <= Max` | 0 | Reflection.h L893 |
| `Offset <= Destination.size() && Destination.size() - Offset >= Source.size()` | 00, 01, 10 | ByteIo.h L86 |
| `OffsetBytes + SizeBytes <= Slot->PushConstantBytes` | 0 | CommandList.cpp L371, CommandList.cpp L398 |
| `Slot != nullptr` | 0 | CommandList.cpp L147, CommandList.cpp L294, CommandList.cpp L319, CommandList.cpp L343, CommandList.cpp L356, CommandList.cpp L367, CommandList.cpp L394 |
| `Slot.Type == Key \|\| Slot.Descriptor->Name != Descriptor.Name` | 00 | World.h L390 |
| `Slot.Type == Key \|\| Slot.Name != std::string_view(TuningType::TuningName)` | 00 | World.h L638 |
| `Source != nullptr` | 0 | CommandList.cpp L631 |
| `Source != nullptr && Destination != nullptr` | 00, 01, 10 | CommandList.cpp L516, CommandList.cpp L549, CommandList.cpp L589 |
| `Stage != AnimationStage::Prepare && Stage != AnimationStage::Finish` | 00, 01, 10 | AnimationEngine.cpp L788 |
| `Target.IsValid() && Target.Index < Graph.Textures.size()` | 00, 01, 10 | RenderGraph.cpp L37, RenderGraph.cpp L68, RenderGraph.cpp L100, RenderGraph.cpp L130 |
| `Texture.IsValid() && Texture.Index < Graph.Textures.size()` | 00, 01, 10 | RenderGraph.cpp L161 |
| `false` | 항상 | PlayerSpawn.cpp L65, RuntimeFrame.cpp L360, World.cpp L521 |
