# Horror Sample

Stage 3 공포 샘플입니다.
불 꺼진 호텔 1층을 1인칭으로 돌아다니며 손전등으로 앞을 비추고, 열쇠를 찾아 잠긴 문을 열어 하역장 출구로 나갑니다.
M13~M20 엔진 기능을 한 게임 안에서 함께 써 보는 것이 목적이고(ROADMAP Stage 3), 지금은 뼈대 단계입니다.
실행기에서 `[1] 씬 열기` > `horror_sample`을 고르면 `plana_horror_sample.exe`로 열립니다.

## 조작법

| 입력 | 동작 |
| --- | --- |
| 화면 클릭 | 마우스 잠금 (커서가 사라지고 마우스로 시점 회전) |
| 마우스 이동 (또는 우스틱) | 시점 회전 |
| `W` / `A` / `S` / `D` (또는 좌스틱) | 이동 (걷기 2 m/s) |
| `Left Shift` | 달리기 (4.5 m/s) |
| `E` / `F` (또는 패드 서쪽 버튼) | 타이틀에서 시작; 바라보는 문·서랍 열기·닫기, 열쇠 줍기, 메모 읽기 |

## 호텔 1층

- 36 × 20 m, 천장 높이 3 m, 방 11개가 폭 2 m 순환 복도에 문 하나씩으로 붙어 있습니다.
- 북쪽: 사무실(잠김), 라운지, 경비실.
  남쪽: 101호, 로비(시작 위치), 102호.
  서쪽: 주방(잠김).
  동쪽: 세탁실.
  가운데: 식당, 바, 린넨실.
- 열쇠 순서: 바 카운터의 사무실 열쇠 → 사무실 책상 서랍 속 출입 카드 → 주방 → 주방 뒷문으로 하역장.
- 메모 3장이 로비 데스크, 사무실 책상, 주방 조리대에 있습니다; 읽은 메모는 캐릭터의 `MemoLog`에 남고, 읽은 메모를 바라보는 동안 화면 아래에 글이 뜹니다(게임은 멈추지 않습니다).
- 소리: 문 열림·닫힘·잠김, 서랍, 열쇠, 메모, 추적자 발소리가 그 물건이나 추적자 자리에서 나고, 카메라 기준 거리와 좌우로 들립니다.
  효과음은 `scripts/generate_horror_sample_sounds.py`가 합성한 파일과 사운드 큐(`content/audio/`)이고, 각 물건 컴포넌트의 `*Sound` 필드가 큐를 고릅니다.
  추적자 발소리는 엔진 `FootstepSound` 컴포넌트가 걷기 애니메이션의 발 디딤마다 세 가지 중 하나를 냅니다.
  벽 너머 소리는 줄고 먹먹해지며, 방마다 잔향 영역(작은 방, 타일 방, 복도)이 있고, 주방 냉장고가 웅웅거리고 세탁실 배관에서 물이 떨어집니다.
- 빛은 카메라에 붙은 손전등과 복도 모퉁이·로비의 희미한 비상등뿐이고, 하역장만 달빛을 받습니다.
- 첫 열쇠를 주우면 동쪽 복도에 추적자(표준 마네킹)가 나타나 링 복도의 네 모서리를 순찰합니다(1.2 m/s).
  시야(90도, 15 m)에 들어오면 본 자리로 쫓아오고(1.9 m/s, 뛰지 않음), 8초 동안 못 보면 마지막으로 보거나 들은 자리를 15초 수색한 뒤 순찰로 돌아갑니다.
  플레이어가 뛰는 소리(12 m)와 문 쓰는 소리(10 m)를 듣고, 벽 하나마다 절반으로 줄어듭니다.
  길은 내비게이션 메시로 찾고, 길을 막은 잠기지 않은 문은 열고 지나갑니다; 플레이어가 보이는 채로 1.2 m 안에 들면 잡혀 2초 뒤 처음부터 다시 합니다.
- 객실 101·102, 리넨실, 경비실에 옷장이 하나씩 있습니다(`Hiding.cpp`).
  들어가서 문을 닫으면 추적자가 보지 못해 바로 앞에서도 잡히지 않습니다.
  다만 들어가는 모습을 본 추적자는 그 옷장 앞으로 와서 문을 열고 잡습니다.
  상태 전이는 `games/horror_sample/content/behaviors/chaser.behavior.json`에 있습니다.
- 하역장 마당의 탈출 구역에 들어가면 탈출이고, 4초 뒤 타이틀로 돌아갑니다.
- 씬은 타이틀(`Title`)에서 열리고 `interact`를 누르면 판이 시작됩니다.
- 화면: 상태마다 화면 하나(타이틀, 플레이 중 HUD, 잡힘, 탈출)가 그 상태에 들어갈 때 열리고 나갈 때 닫힙니다(`content/ui/`).
  HUD는 바라보는 물건 위에 상호작용 안내(`E  문 열기·닫기`), 읽은 메모의 글, 오른쪽 위에 가진 열쇠를 보여 줍니다.
  화면에 나오는 글은 모두 문자열 표 `games/horror_sample/content/loc/ko.json`의 키이고, 메모의 글은 `memo.<메모 이름>` 키입니다.

## 구성

- 레벨은 `scripts/generate_horror_sample_level.py`가 만듭니다: 방·문 배치를 바꾸려면 스크립트를 고치고 다시 실행합니다.
  씬 `games/horror_sample/content/scenes/horror_sample.scene.json`은 프리팹(`games/horror_sample/content/prefabs/horror_sample/`)의 배치만 담습니다.
- 기능마다 파일 하나와 등록 함수가 있고, `HorrorSampleModule`은 그것을 나열만 합니다.
  판에서 일어난 일은 게임 메시지(`Messages.h`)로 주고받아, 쓰는 시스템은 읽는 시스템을 모릅니다.
  - `Players`: 참가한 플레이어에게 `horror_character` 프리팹(보이지 않는 캡슐, `Interactor`, `KeyRing`)을 `PlayerStart`에 만들어 주고, 손전등이 달린 장면 카메라를 그 캐릭터에 태웁니다.
  - `Keys`: `KeyPickup`을 바라보고 `interact`하면 그 열쇠가 캐릭터의 `KeyRing`에 들어가고 물건은 사라지며, `KeyPickedUp` 메시지를 남깁니다.
  - `Flow`: 판 상태 `HorrorState`(Title, Playing, Caught, Escaped)와 탈출 구역(`ExitZone`, 엔진 `Sensor` 콜라이더); 플레이어 캐릭터가 들어오면 `PlayerEscaped` 메시지를 남기고, `end_round`가 `PlayerCaught`·`PlayerEscaped` 메시지로 판을 끝냅니다.
    Playing을 벗어나면 모든 캐릭터가 멈추고, 플레이어 조작은 Playing에서만 됩니다.
  - `Chaser`: 첫 `KeyPickedUp` 메시지에 `ChaserStart`에서 나타나 순찰·추적·수색하고, 잡으면 `PlayerCaught` 메시지를 남기며, Caught에서 `RestartTimer`(`GameTimer`)가 끝나면 씬을 다시 불러옵니다(`SceneLoadRequest`).
    플레이어와 캐릭터처럼 두 엔티티입니다: 몸(`chaser` 프리팹: 메시, 감지, 내비게이션)과 그 몸을 조종하는 AI 컨트롤러(`chaser_controller` 프리팹: `AiController`, `Behavior`, `Chaser`).
  - `Drawers`: 서랍은 윗면 가운데에 원점을 둔 `KinematicMover`이고, `interact`로 앞쪽으로 빼고 넣습니다; 처음 열 때 `Contents` 프리팹(출입 카드)이 서랍 안에 나타납니다.
  - `Memos`: `Memo`를 바라보고 `interact`하면 캐릭터의 `MemoLog`에 남고 `MemoRead` 메시지를 남깁니다.
  - `Hud`: 매 틱 플레이어 캐릭터의 초점·열쇠·메모를 게임 리소스 `HorrorHud`에 문자열 표 키로 적고, 화면의 `UiBind`가 그것을 복사합니다; 상태마다 화면을 열고 닫는 시스템도 여기 있습니다.
  - `Doors`: 문은 경첩에 원점을 둔 엔진 `KinematicMover`이고, `interact`로 열고 닫습니다; `RequiredKey`가 있으면 그 열쇠가 있어야 열리고, 한 번 열리면 계속 열린 상태(`Unlocked`)입니다.
- 열쇠 맞음·문 열림·잡힘·탈출 같은 규칙은 `World` 없이 시험하는 함수(`HasKey`, `AddKey`, `CanOperateDoor`, `OperateDoor`, `OperateDrawer`, `AddMemo`, `ChaserStateOf`, `ChaserSpeedMps`, `IsHeardRunning`, `IsCatching`, `OpensHidingSpot`)이고, Headless 테스트(`tests/games/horror_sample/`)는 에이전트가 `sim_step` 입력만으로 타이틀에서 시작해 열쇠 두 개(하나는 서랍 속)와 메모를 거쳐 하역장으로 탈출하고 타이틀로 돌아오는 판 전체와, 잡히면 처음부터 다시 시작하는 흐름, 추적자의 순찰 → 추적 → 수색 → 순찰과 문 너머 뛰는 소리를 듣고 문을 열어 쫓아오는 흐름, 숨는 걸 본 추적자가 옷장을 열어 잡는 흐름과 보지 못한 추적자가 옷장 앞을 수색하다 떠나는 흐름, 순찰 → 복도에서 발견 → 닫힌 린넨실 문을 열고 쫓아옴 → 옷장에 숨은 플레이어를 놓침 → 수색 → 순찰로 복도에 돌아가는 NPC AI 완료 시나리오, 같은 입력으로 1,000프레임을 작업 스레드 1개와 4개로 돌려 추적자 위치·상태가 비트 단위로 같은지를 확인합니다.
