# Showcase

엔진 기능을 기능별 레벨로 보여 주는 프로젝트입니다.
첫 화면에서 레벨을 고르면 그 씬이 열립니다.
지금 있는 레벨은 UI 하나이고, 새 기능의 예제는 새 게임 프로젝트가 아니라 이 프로젝트의 레벨로 넣습니다.
장르 예제(`first_person_sample`, `third_person_sample`, `horror_sample`)는 조작과 규칙이 서로 달라 따로 둡니다.
실행기에서 `[1] 씬 열기` > `showcase`를 고르면 `plana_showcase.exe`로 열립니다.

## 레벨 넣기

1. 씬을 `games/showcase/content/scenes/<레벨>.scene.json`에 만듭니다.
2. `prefabs/level_menu.prefab.json`의 `LevelMenu.levels`에 이름과 씬을 한 줄 넣습니다.
3. `ko.json`에 `level.<이름>`과 `level.<이름>.note`를 넣습니다.
4. 게임 코드가 필요하면 `src/<레벨>/`에 기능마다 파일 하나로 두고 `ShowcaseModule`에 등록합니다.

## UI Showcase

섬에 편지를 나르는 배달부의 마지막 배편이라는 한 가지 상황을 여덟 가지 스타일, 열세 화면으로 보여 줍니다.

| 화면 (`content/ui/ui_showcase/`) | 스타일 | 볼 것 |
| --- | --- | --- |
| `poster_title` | 포스터 | 순서대로 들어오는 큰 글자, 반복 동작 |
| `poster_gear` | 포스터 | 고를 때마다 다시 재생되는 이름과 그림 |
| `poster_results` | 포스터 | 숫자 세기, 한 줄씩 나오는 목록, 도장처럼 찍히는 등급 |
| `poster_departures` | 포스터 | 목록 안의 목록, 크기 바인딩으로 넘기는 플랩 |
| `minimal_title` | 미니멀 | 3D 장면 위의 타이틀, 화면마다 다른 카메라 |
| `minimal_bag` | 미니멀 | 월드 위치에 붙은 이름표(Spatial UI) |
| `document_bag` | 문서와 소품 | 게임 속 물건처럼 보이는 화면(Diegetic UI) |
| `document_settings` | 문서와 소품 | 슬라이더, 체크박스, 드롭다운, 한글 입력 |
| `material_storage` | 실물 모방 | 끌어서 놓기, 줄바꿈 격자 |
| `scan_hud` | SF | 물체를 따라가는 틀, 나침반 띠, 화면 전체의 피격 효과(Meta UI) |
| `anime_upgrade` | 서브컬처 | 차오르는 막대, 미리 보는 증가량, 쓸 수 없는 버튼 |
| `casual_shop` | 캐주얼 | 산 카드만 튀는 동작, 세어지는 돈 |
| `pixel_dialogue` | 픽셀 | 한 글자씩 나오는 대사, 선택지, 9-slice 틀 |

### 조작법

| 입력 | 동작 |
| --- | --- |
| 마우스, 또는 방향키와 `Enter` | 고르기와 누르기 |
| `Esc` (또는 패드 Start) | 화면 목록; 목록에서는 레벨 고르기로 돌아가기 |
| 왼쪽 아래 `이전` / `다음` / `목록` | 화면 넘기기 |
| `Q` / `E` (또는 패드 L1 / R1) | 스캔 HUD에서 화면 넘기기 |
| `A` / `D` (또는 좌스틱) | 스캔 HUD에서 둘러보기 |
| `Space` (또는 패드 남쪽 버튼) | 스캔 HUD에서 충격 받기 |

### 새 게임에 가져다 쓰기

- 화면 파일 하나, `styles.json`의 그 화면 스타일, `ko.json`의 문자열, 그리고 화면이 읽는 게임 리소스 하나를 가져가면 됩니다.
- 화면은 게임 리소스(`<이름>Resource`)의 필드를 `UiBind`로 읽고, 누른 것은 `UiAction`으로 게임에 알립니다.
  게임 코드는 노드 이름을 모르고, 화면은 규칙을 모릅니다.
- `BagResource` 하나를 `poster_gear`, `minimal_bag`, `document_bag`이 함께 읽습니다.
  스타일을 바꾸는 일은 화면 파일만 바꾸는 일입니다.
- 게임 값이 바뀔 때마다 동작을 다시 보여 주려면 횟수를 세는 필드(`ShopOfferItem.buys`, `Scan.hits`)를 `UiClip.play_count`에 바인딩합니다.
  화면을 열 때 재생하지 않으려면 `autoplay`를 끕니다.
- 화면에 나오는 물건, 상점 가격, 대사, 배 시간표는 모두 프리팹의 컴포넌트 값입니다.

## 구성

- `LevelMenu`가 첫 화면과 레벨 이동을 맡습니다.
- `ui_showcase/UiPages`가 카메라 엔티티의 `UiPage`를 순서대로 세워 화면과 카메라를 함께 바꿉니다.
- 화면 하나가 프리팹 하나(`content/prefabs/ui_showcase/<화면>_page.prefab.json`)이며, 그 화면의 카메라와 값(가격, 대사 등)을 담습니다.
- 나머지 `ui_showcase/` 파일은 화면 기능 하나씩입니다: `Bag`, `Report`, `Departures`, `SettingsForm`, `Storage`, `Scan`, `Upgrade`, `Shop`, `Dialogue`.
- 폰트(`content/ui/fonts/`)는 모두 SIL OFL 1.1, 모델은 Poly Haven CC0이며 각 폴더의 `LICENSE.txt`에 적혀 있습니다.
