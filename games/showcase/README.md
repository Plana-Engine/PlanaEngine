# Showcase

엔진 기능을 기능별 레벨로 보여 주는 프로젝트입니다.
레벨 하나가 씬 하나이고, 런처나 에디터에서 고른 레벨이 바로 열립니다.
지금 있는 레벨은 UI, 재질, 물이고, 새 기능의 예제는 새 게임 프로젝트가 아니라 이 프로젝트의 레벨로 넣습니다.
장르 예제(`first_person_sample`, `third_person_sample`, `horror_sample`)는 조작과 규칙이 서로 달라 따로 둡니다.
실행기에서 `[1] 씬 열기` > `showcase`를 고르면 `plana_showcase.exe`로 열립니다.

## 레벨 넣기

1. 씬을 `games/showcase/content/scenes/<이름>.scene.json`에 만듭니다.
   이름은 `ui`처럼 짧게 짓습니다.
   이 폴더의 씬은 모두 런처에 레벨로 나오므로 레벨이 아닌 씬은 두지 않습니다.
2. `games/showcase/content/localization/ko.json`에 런처가 보여 줄 제목 `level.<이름>`과 설명 `level.<이름>.note`를 넣습니다.
3. 레벨을 끝내는 버튼이나 `cancel_action`에는 UI 동작 `showcase.quit`을 씁니다.
4. 게임 코드가 필요하면 `src/<레벨>/`에 기능마다 파일 하나로 두고 `ShowcaseModule`에 등록합니다.
5. 런처는 레벨마다 따로 보여 줍니다.
   그 레벨의 그림 `showcase_<이름>.webp`(1920x1080)와 아이콘 `showcase_<이름>_icon.webp`(104x104)를 `tools/launcher/ui/`에 두고 `launcher.js`의 `PICTURED`에 이름을 넣습니다.

## Material Showcase

같은 작업장 건물 다섯 칸을 나란히 세우고, 칸마다 재질의 상태만 다르게 했습니다: 그대로, 젖음, 때, 마모, 페인트.
벽돌, 철, 나무, 콘크리트 스캔 네 가지와 셰이더 하나(`engine://shaders/LayeredSurface.slang`)로 만들며, 상태마다 텍스처를 더하지 않습니다.

| 입력 | 동작 |
| --- | --- |
| 칸 이름, 또는 아래 `상태` | 칸 고르기; 보는 자리는 그대로 두고 옆 칸으로 옮겨 비교하기 |
| 아래 `보기` | 전체, 한 칸, 재질마다 가까이 보기 |
| `물기`, `때`, `마모` | 고른 칸을 직접 바꾸기 |
| `Esc` (또는 패드 Start) | 끝내기 |

- 칸 하나는 `AgedUnit`을 가진 프리팹이고, `AgedUnits`가 자식 메시의 `MaterialOverride.shader_params`에 물기, 때, 마모를 씁니다.
- `UnitCamera.views`의 첫 자리는 줄 전체, 나머지는 칸을 기준으로 한 자리입니다.
- 스캔은 `python scripts/content/material_library.py --game games/showcase --pick <재질>/<변형>`으로 넣고, 칠한 색처럼 이 레벨에만 있는 재질은 `games/showcase/content/materials/material_showcase/`에 둡니다.
- 스캔과 하늘은 Poly Haven의 CC0이며 각 폴더의 `README.md`나 `LICENSE.txt`에 적혀 있습니다.

## UI Showcase

게임에 흔히 쓰는 화면을 일곱 가지 스타일, 열두 장으로 보여 줍니다.

| 화면 (`games/showcase/content/ui/ui_showcase/`) | 스타일 | 볼 것 |
| --- | --- | --- |
| `poster_title` | 포스터 | 순서대로 들어오는 큰 글자, 반복 동작 |
| `poster_gear` | 포스터 | 고를 때마다 다시 재생되는 이름과 그림 |
| `poster_results` | 포스터 | 숫자 세기, 한 줄씩 나오는 목록, 도장처럼 찍히는 등급 |
| `poster_schedule` | 포스터 | 목록 안의 목록, 크기 바인딩으로 넘기는 플랩 |
| `minimal_title` | 미니멀 | 3D 장면 위의 타이틀, 화면마다 다른 카메라 |
| `minimal_bag` | 미니멀 | 월드 위치에 붙은 이름표(Spatial UI) |
| `document_bag` | 문서와 소품 | 게임 속 물건처럼 보이는 화면(Diegetic UI) |
| `document_settings` | 문서와 소품 | 슬라이더, 체크박스, 드롭다운, 한글 입력 |
| `material_storage` | 실물 모방 | 끌어서 놓기, 줄바꿈 격자 |
| `scan_hud` | SF | 물체를 따라가는 틀, 나침반 띠, 화면 전체의 피격 효과(Meta UI) |
| `hero_window` | 서브컬처 | 3D 캐릭터와 겹친 캐릭터창, 탭마다 움직이는 카메라, 선으로 이어진 기술 나무, 대사에 맞춘 표정, 화면에 들어올 때의 인사 |
| `workbench` | 콘솔 게임 | 길게 눌러 채우는 둥근 게이지, 부품마다 다가가는 카메라, 개조한 만큼 밝아지는 랜턴 |

### 조작법

| 입력 | 동작 |
| --- | --- |
| 마우스, 또는 방향키와 `Enter` | 고르기와 누르기 |
| `Esc` (또는 패드 Start) | 화면 목록; 목록에서는 끝내기 |
| 왼쪽 아래 `이전` / `다음` / `목록` | 화면 넘기기 |
| `Q` / `E` (또는 패드 L1 / R1) | 스캔 HUD와 작업대에서 화면 넘기기 |
| `A` / `D` (또는 좌스틱) | 스캔 HUD에서 둘러보기 |
| `Space` (또는 패드 남쪽 버튼) | 스캔 HUD에서 충격 받기 |
| `W` / `S` (또는 패드 십자 위아래) | 작업대에서 부품 고르기 |
| `F` 길게 (또는 패드 남쪽 버튼) | 작업대에서 개조하기; 마우스로는 한 번 누르기 |
| `R` (또는 패드 북쪽 버튼) | 작업대를 처음 상태로 되돌리기 |

### 새 게임에 가져다 쓰기

- 화면 파일 하나, `styles.json`의 그 화면 스타일, `ko.json`의 문자열, 그리고 화면이 읽는 게임 리소스 하나를 가져가면 됩니다.
- 화면은 게임 리소스(`<이름>Resource`)의 필드를 `UiBind`로 읽고, 누른 것은 `UiAction`으로 게임에 알립니다.
  게임 코드는 노드 이름을 모르고, 화면은 규칙을 모릅니다.
- `BagResource` 하나를 `poster_gear`, `minimal_bag`, `document_bag`이 함께 읽습니다.
  스타일을 바꾸는 일은 화면 파일만 바꾸는 일입니다.
- 게임 값이 바뀔 때마다 동작을 다시 보여 주려면 횟수를 세는 필드(`Workbench.builds`, `Scan.hits`)를 `UiClip.play_count`에 바인딩합니다.
  화면을 열 때 재생하지 않으려면 `autoplay`를 끕니다.
- 캐릭터의 능력치와 기술, 물건, 부품값, 일정는 모두 프리팹의 컴포넌트 값입니다.
- 캐릭터를 더하려면 `Hero` 프리팹과 무대 프리팹을 하나씩 만들고 문자열, 초상화, 애니메이션 그래프를 넣습니다.
- 그래프에는 서 있는 상태와 `HeroGreeting.state_name`에 적은 인사 상태가 있어야 합니다.
- 단추 그림은 `InputPrompt`가 고르므로 키보드와 패드 가운데 마지막에 쓴 쪽으로 바뀝니다.

## 구성

- `QuitAction`이 `showcase.quit`을 받아 게임을 끝냅니다.
- `ui_showcase/UiPages`가 카메라 엔티티의 `UiPage`를 순서대로 세워 화면과 카메라를 함께 바꿉니다.
- 화면 하나가 프리팹 하나(`games/showcase/content/prefabs/ui_showcase/<화면>_page.prefab.json`)이며, 그 화면의 카메라와 값(시간표, 물건 등)을 담습니다.
- 나머지 `ui_showcase/` 파일은 화면 기능 하나씩입니다: `Bag`, `Report`, `Schedule`, `SettingsForm`, `Storage`, `Scan`, `Roster`(캐릭터창), `RosterStage`(그 카메라와 표정과 인사), `Workbench`.
- 폰트(`games/showcase/content/fonts/`)는 모두 SIL OFL 1.1, 아이콘은 Phosphor(MIT), 모델은 Poly Haven과 VRoid의 CC0이며 각 폴더의 `LICENSE.txt`에 적혀 있습니다.

## Water Showcase

이끼 낀 바위 사이로 떨어지는 작은 폭포가 맑은 연못에 고였다가 개울로 흘러 내려갑니다.

| 입력 | 동작 |
| --- | --- |
| 오른쪽 마우스 버튼을 누른 채 마우스와 `W` `A` `S` `D` | 둘러보기 |

- 개울의 흐름은 `games/showcase/content/water/water_showcase/stream.water.json`을 쿠커가 지형 모델 위에서 계산한 것입니다.
  통나무와 돌은 그 흐름을 타고 뜨거나 가라앉고, 물결과 물보라를 만듭니다.
- 물 표면은 메시 하나(`pool`)와 셰이더 하나(`games/showcase/content/shaders/water_showcase/WaterPool.slang`)입니다.
  정점 색의 빨강과 초록이 흐름, 파랑이 거품입니다.
  `Input.Behind`로 바닥을 읽어 굴절과 물빛을 그리고, `Input.Ripples`로 물결을 더합니다.
- 물줄기는 바위 위로 물 입자를 흘려 본 유체 시뮬레이션의 2.2초(64장면)를 텍스처에 구워 재생합니다(`SimulatedFall.slang`).
  게임 중에는 시뮬레이션을 돌리지 않습니다.
  셰이더는 앞뒤 두 장면을 Uv1에 적힌 흐름만큼 옮겨 섞어서, 장면 사이에서도 물이 흐릅니다.
- 바위와 땅(`WetStone.slang`)은 정점 색의 알파가 젖은 정도이고, 이끼는 위를 보는 면에 셰이더가 입힙니다.
- 바위, 식물, 땅, 하늘은 Poly Haven의 CC0이며 각 폴더의 `LICENSE.txt`에 적혀 있습니다.
