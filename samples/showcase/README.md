# Showcase

엔진 기능을 기능별 레벨로 보여 주는 프로젝트입니다.
레벨 하나가 씬 하나이고, 런처나 에디터에서 고른 레벨이 바로 열립니다.
지금 있는 레벨은 상호작용, AI, 연출, 소리, 짧은 탈출 게임, 겨울 습지, UI, 재질, 날씨, 연기, 폭발, 모닥불, 마법, 메시 파괴, 물, 카툰 렌더링이고, 새 기능의 예제는 새 게임 프로젝트가 아니라 이 프로젝트의 레벨로 넣습니다.
장르 예제(`first_person_sample`, `third_person_sample`)는 조작과 규칙이 서로 달라 따로 둡니다.
`run_plana.bat showcase`은 빌드하고 Editor로 열고, `cargo build` 뒤에 `target\debug\plana --game showcase`를 실행하면 바로 플레이합니다.

## 레벨 넣기

1. 씬을 `samples/showcase/content/scenes/<이름>.scene.json`과 놓인 물체마다 파일 하나가 있는 옆 폴더 `<이름>.scene/`에 만듭니다.
   이름은 `ui`처럼 짧게 짓습니다.
   이 폴더의 씬은 모두 런처에 레벨로 나오므로 레벨이 아닌 씬은 두지 않습니다.
   한 레벨에 씬이 더 있으면(`smoke`의 밤처럼) `scenes/<이름>/`에 두고, `LevelVariants`에 적어 화면 왼쪽 아래 단추로 오갑니다.
2. `samples/showcase/content/localization/ko.json`에 런처가 보여 줄 제목 `level.<이름>`과 설명 `level.<이름>.note`를 넣습니다.
3. 레벨을 끝내는 버튼이나 `cancel_action`에는 UI 동작 `game.quit`을 씁니다.
4. 게임 코드가 필요하면 `src/<이름>_showcase/`에 기능마다 파일 하나로 두고, 그 파일의 `register_types`와 `add_systems`를 `src/lib.rs`의 `Showcase`가 부르게 합니다.
5. 런처는 레벨마다 따로 보여 주고 따로 받습니다.
   레벨의 씬과 위 폴더의 코드가 부르는 파일을 따라가 그 레벨만 쓰는 파일을 가려내므로 적을 목록은 없습니다.
   확인은 `plana_cooker --list-level-files --input samples/showcase`로 합니다.
   그 레벨의 그림 `showcase_<이름>.webp`(1920x1080)와 아이콘 `showcase_<이름>_icon.webp`(104x104)를 `tools/launcher/ui/`에 두고 `launcher.js`의 `PICTURED`에 이름을 넣습니다.
6. 걸어 다니는 레벨은 `play/`의 플레이어, HUD, 목표를 씁니다.
   `level.prefab.json`의 `PlayLevel.goals`에 목표를 적고 `ko.json`에 `goal.<목표>`를 넣으면 화면 왼쪽 위에 나오고, 규칙은 `ReachGoalRequest`를 보내 목표를 끝냅니다.
   레벨을 끝까지 플레이하는 시나리오를 `content/playtests/<이름>.playtest.json`에 두고 `tools/agent/tests/all/playtests.rs`에 넣습니다.
   실행은 에이전트 명령 `playtest_run`으로 합니다.

## 걸어 다니는 레벨

상호작용, AI, 연출, 소리 레벨은 방 하나씩이고, 탈출 레벨은 그 기능을 모두 섞은 짧은 게임이며, 습지는 3인칭으로 걷는 야외입니다.
왼쪽 위에 할 일이 나오고, 하고 나면 노랗게 바뀝니다.

| 입력 | 동작 |
| --- | --- |
| `W` `A` `S` `D`와 마우스 (또는 패드 스틱) | 걷기와 둘러보기 |
| `Shift` | 뛰기; 발소리가 멀리 들립니다 |
| `E` | 보고 있는 것 쓰기 |
| `Esc` | 끝내기; 탈출 레벨에서는 일시정지 메뉴 |

| 레벨 | 볼 것 | 코드 (`src/`) |
| --- | --- | --- |
| `interaction` | 문, 서랍, 열쇠, 메모, 숨는 옷장 | `interaction_showcase/` |
| `ai` | 순찰하고, 보고, 듣고, 쫓고, 길이 막히면 돌아가는 적; 머리 위에 지금 생각이 나옵니다 | `ai_showcase/` |
| `sequence` | 무대 위의 컷신, 스크린의 영상 | `sequence_showcase/` |
| `sound` | 방마다 다른 잔향, 소리의 방향과 거리 | `sound_showcase/` |
| `marsh` | 눈과 진흙에 남는 자국, 몸에 밀리는 갈대, 땅에 따라 바뀌는 발소리, 눈이 오고 녹는 날씨 | `marsh_showcase/` |
| `escape` | 열쇠, 문, 체크포인트, 잡힌 뒤 다시 하기, 일시정지 메뉴, 다음 씬으로 나가기 | `escape_showcase/` |

- 문은 `Door`이고 `required_key`를 적으면 그 열쇠가 있어야 열립니다.
  서랍과 철문은 밀려서 움직이는 `SlidingPart`입니다.
- 철문은 `NavigationObstacle`을 가져서, 닫으면 적의 길이 다른 쪽으로 다시 정해집니다.
- 적의 판단은 `content/behaviors/chaser.behavior.json`에 있고, 빠르기와 시야는 `chaser_controller.prefab.json`의 값입니다.
- 소리 레벨의 방은 `ReverbZone`의 값만 서로 다릅니다.
  복도에 마주 선 두 스피커(`HeadphoneSwitch`)는 쓸 때마다 헤드폰 소리를 켜기, 끄기, 자동으로 바꾸고, 앞과 뒤에서 같은 방울을 번갈아 울립니다.
  앞뒤는 약 4kHz가 넘는 높은 소리에서만 구분되므로 종 대신 방울입니다.
- 열쇠를 집을 때마다 `Checkpoint`가 저장되고, 잡히면 그 자리에서 다시 시작합니다.
- 습지의 자국과 갈대에는 레벨 코드가 없습니다: `weather.prefab.json`의 `snow_depth_m`, `ground.prefab.json`의 `mud_depth_m`, 갈대의 `GroundCover`가 전부입니다.
  날씨는 갬, 눈, 해빙을 돌며, 눈이 오면 발자국이 메워지고 녹으면 진흙 자국에 물이 고입니다.
  지형, 갈대, 마른 풀은 `python scripts/content/generate_marsh.py`로 다시 만듭니다.
- `PlayLevel`의 `has_pause_menu`를 켜면 `Esc`가 레벨을 끝내지 않고 일시정지 메뉴를 엽니다.
  멈춤과 메뉴는 `play/pause.rs` 하나에 있으니, 새 게임에 일시정지를 넣을 때 이 파일을 보고 따라 합니다.
  메뉴의 키 바꾸기에는 코드가 없습니다: `pause_menu.ui.json`의 `KeyButton`이 전부입니다.
- 추적자, 문, 열쇠, 메모처럼 여러 레벨이 쓰는 코드는 그 기능을 보여 주는 레벨의 폴더에 있습니다.

## Material Showcase

같은 작업장 건물 다섯 칸을 나란히 세우고, 칸마다 재질의 상태만 다르게 했습니다: 그대로, 젖음, 때, 마모, 페인트.
벽돌, 회칠, 철, 나무, 콘크리트 스캔과 셰이더 하나(`engine://shaders/LayeredSurface.slang`)로 만들며, 마모 칸 말고는 상태마다 텍스처를 더하지 않습니다.
때, 녹, 균열이 생기는 자리는 다섯 칸이 함께 쓰는 텍스처 두 장(`door_aging.png`, `front_aging.png`)에 구워 둡니다.
벽의 회칠은 벽돌 앞에 선 얇은 모델이라, 마모되면 조각으로 떨어져 뒤의 벽돌이 보입니다.
마모 칸의 회칠과 철은 이미 낡은 표면을 찍은 스캔(`damaged_plaster`, `rusted_paint`)이라, `마모`를 바꿔도 달라지지 않습니다.

| 입력 | 동작 |
| --- | --- |
| 칸 이름, 또는 아래 `상태` | 칸 고르기; 보는 자리는 그대로 두고 옆 칸으로 옮겨 비교하기 |
| 아래 `보기` | 전체, 한 칸, 재질마다 가까이 보기 |
| `물기`, `때`, `마모` | 고른 칸을 직접 바꾸기 |
| `Esc` (또는 패드 Start) | 끝내기 |

- 칸 하나는 `AgedUnit`을 가진 프리팹이고, `AgedUnits`가 자식 메시의 `MaterialOverride.shader_params`에 물기, 때, 마모를 씁니다.
- `ViewCamera.views`의 첫 자리는 줄 전체, 나머지는 칸을 기준으로 한 자리입니다.
- 스캔은 `python scripts/content/material_library.py --game samples/showcase --pick <재질>/<변형>`으로 넣고, 칠한 색처럼 이 레벨에만 있는 재질은 `samples/showcase/content/materials/material_showcase/`에 둡니다.
- 건물 모델을 고치면 `python scripts/content/bake_surface_aging.py --game samples/showcase`로 때와 녹의 자리를 다시 굽습니다(약 20초).
  재질은 `custom_mask_texture`로 읽습니다.
- 스캔과 하늘은 Poly Haven의 CC0이며 각 폴더의 `README.md`나 `LICENSE.txt`에 적혀 있습니다.

## Toon Showcase

캐릭터 한 명을 네 가지 빛(낮, 노을, 달밤, 역광)과 여섯 시점(전신, 상반신, 얼굴, 눈, 머리, 옷)으로 보여 줍니다.
`감정`은 동공의 크기와 눈에 비친 빛으로 평온, 놀람, 울컥, 빛을 잃은 눈을 보여 줍니다.
`자세`는 허리에 손, 편하게 서기, 제자리 걷기와 달리기를 바꿔 옷과 머리카락의 움직임을 보여 줍니다.
`빛 돌리기`는 빛을 캐릭터 둘레로 돌려 얼굴 그림자가 넘어가는 모습을 보여 줍니다.

- 왼쪽 목록에는 쿠킹한 휴머노이드 모델이 모두 나옵니다.
  누르면 그 캐릭터가 같은 자세로 서고, 시점은 키에 맞춰집니다.
  새 모델은 `samples/showcase/content/models/`에 넣고 빌드하면 저절로 나옵니다.
  엔진 콘텐츠로 쿠킹한 모델도 나옵니다.
- 빛, 시점, 감정, 자세는 `prefabs/toon_showcase/camera.prefab.json`의 `ToonLooks`에 있습니다.
  한 줄을 더하고 `ko.json`에 `toon_light.<이름>`, `toon_view.<이름>`, `toon_mood.<이름>`, `toon_pose.<이름>`을 넣으면 단추가 생깁니다.
  자세의 이름은 `animation_graphs/toon_2a7.animgraph.json`의 상태 이름입니다.
- 캐릭터의 카툰 데이터(얼굴 그림자 맵, 제어 맵, 부위별 역할)는 모델 옆의 `.cook.json`에 있습니다.
- 캐릭터는 NEFCO의 [2A-7/2ERO](https://booth.pm/ja/items/1197108)(CC BY 4.0)입니다.
  같은 묶음의 의상 셋(코트, 차이나 드레스, 2ERO 전투복)을 넣었습니다.
  모양과 색 텍스처는 원본 그대로 쓰고, 음영용 맵만 더했습니다.
  이 레벨을 배포할 때 제작자 표기를 함께 넣습니다.

## Weather Showcase

작업장 앞 거리에 날씨 하나를 놓고, 화면에서 고른 날씨로 바꿉니다.
유리 지붕 아래는 젖지 않고, 바닥에는 물이 고이고, 유리에는 물방울이 흐르고, 눈은 위를 보는 면부터 쌓입니다.

| 입력 | 동작 |
| --- | --- |
| 아래 `날씨` | 아홉 가지 날씨 가운데 고르기 |
| 아래 `보기` | 전체, 정류장, 바닥, 식물, 캐릭터, 유리 가까이 보기 |
| `Esc` (또는 패드 Start) | 끝내기 |

- 다른 씬에 날씨를 넣으려면 `engine/content/prefabs/weather/`에 있는 날씨 prefab 하나를 놓습니다.
  값을 고치려면 그 prefab의 변형을 만들어 다른 값만 적습니다.
  하늘빛, 비와 눈, 젖은 바닥, 웅덩이, 안개, 바람, 소리는 엔진이 알아서 따라 바꿉니다.
- 게임 도중에 바꾸려면 `Weather`의 값을 바꿉니다.
  `change_sec` 동안 서서히 넘어갑니다.
- 다른 prefab의 날씨로 통째로 바꾸는 코드는 `weather_picker.rs`에 있습니다(`World::read_prefab_root`).
- 짧은 시간에 볼 수 있도록 `samples/showcase/content/tuning/weather.json`에서 물이 고이고 눈이 쌓이는 시간을 줄였습니다.
- 소품과 식물은 Poly Haven의 CC0이며 `samples/showcase/content/models/LICENSE.txt`에 적혀 있습니다.

## UI Showcase

게임에 흔히 쓰는 화면을 일곱 가지 스타일, 열두 장으로 보여 줍니다.

| 화면 (`samples/showcase/content/ui/ui_showcase/`) | 스타일 | 볼 것 |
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
| 마우스, 또는 방향키와 `Enter` (또는 패드 십자·좌스틱과 남쪽 버튼) | 고르기와 누르기 |
| `Esc` (또는 패드 Start) | 화면 목록; 목록에서는 끝내기 |
| 왼쪽 아래 `이전` / `다음` / `목록` | 화면 넘기기 |
| `Q` / `E` (또는 패드 L1 / R1) | 화면 넘기기 |
| `A` / `D` (또는 좌스틱) | 스캔 HUD에서 둘러보기 |
| `Space` (또는 패드 남쪽 버튼) | 스캔 HUD에서 충격 받기 |
| `W` / `S` (또는 패드 십자 위아래) | 작업대에서 부품 고르기 |
| `F` 길게 (또는 패드 남쪽 버튼) | 작업대에서 개조하기; 마우스로는 한 번 누르기 |
| `R` (또는 패드 북쪽 버튼) | 작업대를 처음 상태로 되돌리기 |

### 새 게임에 가져다 쓰기

- 화면 파일 하나, `styles.json`의 그 화면 스타일, `ko.json`의 문자열, 그리고 그 기능의 코드 파일(`bag.rs`, `bag_view_model.rs`)을 가져가면 됩니다.
- 화면은 교과서의 MVVM대로 나뉘고, 파일 이름이 그 역할입니다.
  처음 보면 가방(`bag`), 다음은 캐릭터창(`hero`)을 읽습니다.
  - Model `bag.rs`: 게임의 데이터와 규칙.
    화면을 모릅니다.
  - ViewModel `bag_view_model.rs`: 화면에서 고른 것, 버튼이 하는 일, 화면에 보일 값.
    규칙은 Model의 것을 부릅니다.
  - View `minimal_bag.ui.json`: 모양과 배치.
- 화면과 함께 움직이는 3D는 세계에 있는 것마다 파일 하나이고, 모두 Model입니다: 히어로 `hero.rs`, 카메라 `hero_camera.rs`.
  히어로는 카메라를 모르고, 카메라는 지정된 엔티티를 찍을 뿐 히어로를 모릅니다.
  배경은 프리팹이고, 스스로 바뀌는 것이 있을 때만 파일이 있습니다(`workbench_light.rs`, `toon_stage.rs`).
- ViewModel이 Model을 알고, Model은 ViewModel을 모릅니다: ViewModel이 고른 히어로를 `HeroCamera.target`에 넣고, 돌리기와 대사를 그 히어로의 `HeroPose`에 넣습니다.
  ViewModel은 목록에서 고른 줄, 탭, 스킬 칸처럼 화면에서 고른 것을 기억합니다.
- 탭마다 하는 일이 다르면 ViewModel 파일도 나눕니다: `hero_view_model.rs`가 히어로와 탭을 고르고, 레벨, 장비, 스킬, 대사는 `hero_level_view_model.rs`처럼 저마다 고른 것, 버튼, 보일 값을 갖습니다.
- 화면은 ViewModel의 필드를 `UiBind`로 읽고, 누른 것은 `UiAction`으로 게임에 알립니다.
  게임 코드는 노드 이름을 모르고, 화면은 규칙을 모릅니다.
- ViewModel은 화면이 아니라 게임의 개념마다 하나입니다: `poster_gear`, `minimal_bag`, `document_bag`이 `BagViewModel`(가방)과 `BagItemViewModel`(고른 물건)을 함께 읽습니다.
  스타일을 바꾸는 일은 화면 파일만 바꾸는 일입니다.
- 게임 값이 바뀔 때마다 동작을 다시 보여 주려면 횟수를 세는 필드(`WorkbenchViewModel.builds`, `ShieldViewModel.hits`)를 `UiAnimation.replay_trigger`에 바인딩합니다.
  화면을 열 때 재생하지 않으려면 `autoplay`를 끕니다.
- 캐릭터의 능력치와 기술, 물건, 부품값, 일정은 모두 프리팹의 컴포넌트 값입니다.
- 캐릭터를 더하려면 `Hero` 프리팹과 무대 프리팹을 하나씩 만들고 문자열, 초상화, 애니메이션 그래프를 넣습니다.
- 그래프에는 서 있는 상태와 `HeroPose.greeting`에 적은 인사 상태가 있어야 합니다.
- 단추 그림은 `InputPrompt`가 고르므로 키보드와 패드 가운데 마지막에 쓴 쪽으로 바뀝니다.
- 포커스와 상관없이 정해진 키로 눌리는 버튼은 `ButtonShortcut`에 입력 액션 이름을 적습니다(`page_bar.ui.json`의 이전과 다음).

## Smoke

드럼통에서 피어오르는 연기를 낮과 밤에 보여 줍니다.
연기는 `engine/content/particles/smoke_column.particle.json`이고, `SixWayLight`로 해와 불빛과 조명을 받습니다.
마당(`yard.prefab.json`)과 하늘, 조명, 카메라는 프리팹으로 나뉘어 있어, 다른 입자 효과는 씬에 프리팹 하나를 더해 보여 줍니다.

## Explosion

폭발 하나를 낮과 밤에 되풀이해 보여 줍니다.
게임에는 엔진 프리팹 `engine://prefabs/effects/explosion.prefab.json`을 폭발할 자리에 만들면 되고, 한 번 터진 뒤 그을린 자국이 남습니다.
`repeating_explosion.prefab.json`은 그 프리팹을 되풀이하게만 바꾼 variant입니다.
불빛은 이펙트 안의 `Light` 이미터가 내므로 조명을 따로 놓지 않습니다.
밤 씬은 불꽃의 색이 하얗게 날아가지 않게 연기 레벨보다 노출이 어둡습니다(`explosion_night_view.prefab.json`).

## Campfire

엔진 프리팹 `engine://prefabs/campfire/campfire.prefab.json`을 밤 마당에 놓은 레벨입니다.

## Magic Showcase

폐허가 된 성당에서 마법사가 비전 화살을 쏘고 석상이 부서지는 약 12초의 장면입니다.
끝나면 씬을 다시 열어 처음부터 되풀이하고, `Esc`(또는 패드 Start)로 나갑니다.

| 볼 것 | 파일 (`samples/showcase/content/`) |
| --- | --- |
| 네 겹이 서로 거꾸로 도는 마법진 (`Dissolve.aligned`, `render.facing = Effect`) | `prefabs/magic_showcase/cast.prefab.json` |
| 빛을 끌어모으는 소용돌이 (`Vortex`, `SpawnRing`) | `particles/magic_showcase/cast.particle.json` |
| 날아가는 화살과 끊기지 않는 꼬리 | `prefabs/magic_showcase/bolt.prefab.json` |
| 시간차로 이어지는 폭발, 먼지, 바닥에 남는 문양 (`spawn.delay_sec`) | `prefabs/magic_showcase/blast.prefab.json` |
| 물리로 날아가는 석상 조각과 바닥 돌판 | `prefabs/magic_showcase/statue/`, `floor/`의 `BreakAway` |

`SpellCaster` 하나에 시전, 화살, 폭발 프리팹과 표적을 넣으면 다른 씬에서도 같은 마법을 씁니다.
화면 공간 반사는 그래픽 설정을 따르며 기본값은 꺼짐입니다.

## Destruction Showcase

쇠공을 던져 콘크리트 벽, 기둥, 방호벽, 나무통, 유리를 부수는 마당입니다.
벽에는 구멍이 나고, 기둥은 맞은 곳 위가 쓰러지고, 나무통은 통째로 부서집니다.

| 입력 | 동작 |
| --- | --- |
| 왼쪽 마우스 버튼 | 가리킨 곳으로 쇠공 던지기 |
| 오른쪽 마우스 버튼을 누른 채 마우스와 `W` `A` `S` `D` | 둘러보기 |
| `R` | 모두 다시 세우기 |
| `Esc` | 끝내기 |

- 모델을 부서지게 하려면 옆의 `.cook.json`에 `fracture`의 재질을 적고, 프리팹에 `Breakable`을 붙입니다.
- `iron_balls.rs`는 공이 곧 닿을 물체에 `BreakRequest`를 보내기만 합니다.
  조각, 쓰러짐, 먼지, 사라지는 때는 엔진이 맡습니다.
- 벽, 기둥, 유리와 틀은 `python scripts/content/generate_breakable_props.py`로 만들고, 콘크리트 텍스처는 Poly Haven의 CC0입니다.

## 구성

- `quit_action.rs`가 `game.quit`을 받아 게임을 끝냅니다.
- `ViewCamera`가 카메라에 적어 둔 자리 사이를 옮겨 다닙니다: 재질과 날씨 레벨이 함께 씁니다.
- `toon_showcase/`에서 `ToonLooks`가 고를 수 있는 빛, 시점, 감정, 자세를 담고, `toon_character.rs`가 캐릭터를, `toon_camera.rs`가 카메라를, `toon_stage.rs`가 해와 하늘을 맡습니다.
- `LevelVariants`가 한 레벨의 씬(낮, 밤)을 고르는 단추를 띄우고 씬을 바꿉니다.
- `ui_showcase/UiPages`가 카메라 엔티티의 `UiPage`를 순서대로 세워 화면과 카메라를 함께 바꿉니다.
- 화면 하나가 프리팹 하나(`samples/showcase/content/prefabs/ui_showcase/<화면>_page.prefab.json`)이며, 그 화면의 카메라와 값(시간표, 물건 등)을 담습니다.
- 나머지 `ui_showcase/` 파일은 화면 기능 하나씩입니다: `Bag`, `Report`, `Schedule`, `SettingsForm`, `Storage`, `Scan`, `Hero`(캐릭터창), `Workbench`.
  기능마다 Model과 `_view_model.rs`가 있고, 3D도 움직이면 카메라(`_camera.rs`)처럼 세계에 있는 것마다 파일이 더 있습니다.
- `destruction_showcase/`에서 `iron_balls.rs`가 쇠공을, `level_keys.rs`가 다시 세우기와 끝내기를 맡습니다.
- `magic_showcase/`에서 `spell_cast.rs`가 마법 한 번을, `caster_hands.rs`가 마법사의 손을, `timed_effects.rs`가 빛과 조각의 시간차 동작을, `film_shots.rs`가 카메라 컷과 되풀이를 맡습니다.
- 폰트(`samples/showcase/content/fonts/`)는 모두 SIL OFL 1.1, 아이콘은 Phosphor(MIT), 모델은 Poly Haven과 VRoid의 CC0이며 각 폴더의 `LICENSE.txt`에 적혀 있습니다.

## Water Showcase

이끼 낀 바위 사이로 떨어지는 작은 폭포가 맑은 연못에 고였다가 개울로 흘러 내려갑니다.

| 입력 | 동작 |
| --- | --- |
| 오른쪽 마우스 버튼을 누른 채 마우스와 `W` `A` `S` `D` | 둘러보기 |

- 개울의 흐름은 `samples/showcase/content/water/water_showcase/stream.water.json`을 쿠커가 지형 모델 위에서 계산한 것입니다.
  통나무와 돌은 그 흐름을 타고 뜨거나 가라앉고, 물결과 물보라를 만듭니다.
- 물 표면은 메시 하나(`pool`)와 셰이더 하나(`samples/showcase/content/shaders/water_showcase/WaterPool.slang`)입니다.
  정점 색의 빨강과 초록이 흐름, 파랑이 거품입니다.
  셰이더는 폭포가 만드는 물결과 거품만 정하고, 색과 굴절은 바다와 강이 함께 쓰는 `WaterSurface.slang`이 그립니다.
- 물줄기는 바위 위로 물 입자를 흘려 본 유체 시뮬레이션의 2.2초(64장면)를 텍스처에 구워 재생합니다(`SimulatedFall.slang`).
  게임 중에는 시뮬레이션을 돌리지 않습니다.
  셰이더는 앞뒤 두 장면을 Uv1에 적힌 흐름만큼 옮겨 섞어서, 장면 사이에서도 물이 흐릅니다.
- 바위와 땅(`WetStone.slang`)은 정점 색의 알파가 젖은 정도이고, 이끼는 위를 보는 면에 셰이더가 입힙니다.
- 바위, 식물, 땅, 하늘은 Poly Haven의 CC0이며 각 폴더의 `LICENSE.txt`에 적혀 있습니다.
