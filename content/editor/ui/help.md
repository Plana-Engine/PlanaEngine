# 시작하기

프라나 엔진은 사람과 AI가 같은 에디터에서 함께 게임을 만드는 엔진입니다.
사람이 고친 것과 AI가 고친 것은 같은 기록에 남고, 똑같이 되돌릴 수 있습니다.

## 처음 해 볼 것
- File > Load Scene에서 씬을 엽니다.
- {keys:play_pause} 키나 위쪽의 재생 버튼으로 게임을 실행합니다.
- {keys:stop} 키로 멈추면 재생을 누른 때의 월드로 돌아갑니다.
- 고친 것은 {keys:save_scene} 키로 저장합니다.

## 기능을 못 찾겠을 때
- {keys:search_commands} 키를 누르고 이름을 치면 모든 메뉴 명령을 찾아 바로 실행합니다.
- 버튼 위에 마우스를 올리면 하는 일과 단축키가 나옵니다.
- 단축키는 Edit > Editor Preferences...에서 보고 바꿉니다.

# 화면 구성

- 3D Viewport: 가운데의 게임 화면입니다.
  테두리가 초록색이면 재생 중, 주황색이면 일시정지입니다.
- Outliner: 씬에 있는 엔티티 목록입니다.
  눈 아이콘으로 숨기고 다시 보이게 합니다.
- Details: 선택한 엔티티의 컴포넌트 값을 고칩니다.
- Environment: 지금 연 씬의 모습을 정하는 값이고, 씬과 함께 저장됩니다.
  Env. Light에는 태양, 하늘, 안개가, Post Process에는 노출, 화면 효과, 툰 셰이딩이 있습니다.
  피사계 심도(Depth Of Field)는 카메라를 선택하고 Details에서 고칩니다.
- 드물게 고치는 값은 접힌 Advanced 줄 안에 있습니다. 검색하면 접힌 값도 찾습니다.
- Project Settings: 렌더링, 입력, 물리처럼 모든 씬이 함께 쓰는 값이고, `config` 폴더의 파일에 저장됩니다.
  Edit > Project Settings({keys:open_project_settings})로 열고, 왼쪽에서 종류를 고릅니다.
  검색은 모든 종류에서 찾고, 종류를 누르면 그 안으로 좁힙니다.
  Input에서는 액션마다 키보드·마우스 키와 게임패드 버튼이 두 칸에 보이고, + 버튼을 누른 뒤 키나 버튼을 누르면 맞는 칸에 더해집니다.
  키를 지우거나 마우스 왼쪽 버튼을 넣을 때는 칸에 직접 적습니다(`Space, Mouse Left`).
- AI Chat: AI에게 일을 시킵니다.
- Content Browser: 프리팹을 3D 화면으로 끌어다 놓습니다.
- Output Log: 엔진과 게임의 로그입니다.
- Changes: 아직 저장하지 않은 변경을 보고, 하나씩 저장하거나 버립니다.
- Timeline: 재생한 내용을 기록하고, 원하는 때로 되감습니다.
- Profiler: 프레임마다 걸린 시간을 봅니다.

닫힌 패널은 Window 메뉴에서 다시 엽니다.

# 카메라 움직이기

- 3D 화면에서 마우스 오른쪽 버튼을 누른 채 움직이면 둘러봅니다.
- 오른쪽 버튼을 누른 채 W, A, S, D 키로 날아다닙니다.
- {keys:focus_selection} 키는 선택한 엔티티 앞으로 카메라를 옮깁니다.
- {keys:immersive} 키는 게임 화면만 전체 화면으로 보여 줍니다.
  한 번 더 누르면 에디터로 돌아옵니다.

## 캡처와 녹화
- {keys:capture_viewport} 키나 도구 모음의 카메라 버튼으로 게임 화면을 그림으로 저장합니다.
  클립보드에도 복사되어 메신저 같은 곳에 바로 붙여 넣을 수 있습니다.
- {keys:record_viewport} 키나 비디오 버튼으로 녹화를 시작하고, 한 번 더 눌러 멈춥니다.
  한 번에 30초까지이고 소리는 들어가지 않습니다.
- 저장한 그림과 영상에는 씬, 카메라, 입력, 로그 같은 정보가 함께 들어 있습니다.
  이상한 장면을 녹화해 파일 위치와 몇 초쯤인지 AI에게 알려 주면, AI가 같은 플레이를 다시 돌려 보며 원인을 찾습니다.
- 저장한 파일의 위치는 아래 상태 표시줄에 나옵니다.
- Print Screen 키는 에디터 창 전체를 저장합니다.

## 화면 보기 방식
- {keys:view_lit} 기본 화면, {keys:view_wireframe} 와이어프레임, {keys:view_unlit} 조명 없는 색입니다.
- {keys:next_visualization} 키로 다음 보기 방식으로 넘깁니다.
  전체 목록은 View > Visualization Mode에 있습니다.
- {keys:toggle_debug_draw} 키로 충돌체와 뼈대 같은 디버그 그림을 켜고 끕니다.

# 엔티티 편집

- 3D 화면이나 Outliner에서 클릭해 선택합니다.
- {keys:gizmo_move} 이동, {keys:gizmo_rotate} 회전, {keys:gizmo_scale} 크기 손잡이로 바꿉니다.
- 손잡이를 끄는 동안 Ctrl 키를 누르면 스냅이 반대로 켜지거나 꺼집니다.
- {keys:duplicate_selected} 복제, {keys:delete_selected} 삭제, {keys:rename_selected} 이름 바꾸기입니다.
- 새 엔티티는 Create 메뉴에서 만듭니다.
- 컴포넌트는 Details의 + Add Component 버튼으로 더합니다.

## 색과 커브
- Details, Environment, Project Settings에서 색 칸을 누르면 아래에 색 고르기가 열립니다.
- 파티클의 커브나 그라데이션 그림을 누르면 키를 끌어 옮길 수 있습니다.
  빈 곳을 누르면 키가 생기고, 고른 키는 Remove key 버튼으로 지웁니다.
- 한 번 끈 것은 되돌리기 한 번으로 돌아갑니다.

## 되돌리기
{keys:undo} 키는 가장 최근 편집을, AI가 한 것이라도 되돌립니다.
{keys:redo} 키로 다시 적용합니다.

## 프리팹
- 프리팹은 여러 곳에 똑같이 놓는 엔티티 묶음입니다.
- 엔티티를 선택하고 Edit > Make Prefab...을 누르면 프리팹 파일이 됩니다.

# 재생과 되감기

- {keys:play_pause} 키로 재생하고 일시정지합니다.
- {keys:stop} 키로 멈추면 재생 전의 월드로 돌아가고, 저장하지 않은 편집은 남습니다.
- {keys:step} 키는 한 틱 앞으로, {keys:step_back} 키는 한 틱 뒤로 갑니다.
- {keys:play_slower}, {keys:play_faster} 키로 재생 속도를 바꿉니다.
- 일시정지한 뒤 Timeline의 눈금을 끌면 그때로 되감습니다.

## 게임에 키 입력 주기
3D 화면을 클릭하면 게임이 키 입력을 받습니다.
그동안에는 F1과 Esc까지 모두 게임의 키이고, 에디터는 아래 키만 받습니다.

- {keys:release_game_input} 입력을 에디터로 되찾기
- {keys:play_pause_in_game} 일시정지
- {keys:stop} 멈추기
- {keys:immersive} 전체 화면 켜고 끄기

# 에셋 가져오기

- 모델, 이미지, 소리 파일을 에디터 창에 끌어다 놓거나 File > Import...를 누릅니다.
- 모델을 가져오면 프리팹도 함께 생기고, Content Browser에서 끌어다 놓을 수 있습니다.
- 게임 폴더의 파일을 고치면 실행 중에도 바로 반영됩니다.
- 바뀐 파일이 반영되지 않으면 {keys:reload_all} 키로 모두 다시 읽습니다.

# AI와 함께 만들기

- AI Chat에서 에이전트를 고르고 Connect를 누른 뒤, 하고 싶은 일을 평소 말로 씁니다.
- AI는 지금 열린 씬과 선택한 엔티티를 알고 있어서 "이것 좀 더 밝게"처럼 말해도 됩니다.
- 플레이하다가 이상한 점이 보이면 멈추고 바로 물어보는 것이 가장 빠릅니다.
- AI가 허락을 구하면 채팅 안의 버튼으로 답합니다.
- AI가 바꾸고 아직 저장하지 않은 것은 Changes에서 확인하고, 엔티티 하나씩 버릴 수 있습니다.
- {keys:new_ai_chat} 키는 지금 대화를 끝내고 새 대화를 시작합니다.

# 저장과 개인설정

- {keys:save_scene} 키는 씬과 바꾼 튜닝 값을 게임 폴더에 저장합니다.
- 저장하지 않은 엔티티와 필드에는 *가 붙고, AI가 마지막으로 바꾼 필드에는 * AI가 붙습니다.
- Changes에서 엔티티 하나만 저장하거나(Save) 저장된 상태로 되돌립니다(Discard).
- 저장하지 않은 것이 있으면 에디터를 닫거나 다른 씬을 열기 전에 묻습니다.
- 다른 이름으로 저장하려면 File > Save Scene As...를 누릅니다.
- 게임 키는 게임마다 config/input_bindings.json에 있고, 에디터 단축키와 따로입니다.

## 에디터 단축키 바꾸기
- Edit > Editor Preferences...
  또는 {keys:open_preferences} 키로 엽니다.
- 바꿀 키 버튼을 누르고 새 키를 누릅니다.
  Esc 키는 취소입니다.
- 다른 기능이 쓰던 키를 고르면 그 기능에서는 키가 빠지고, 창 아래에 알려 줍니다.
- 개인설정은 이 컴퓨터의 내 계정에만 저장되고, 게임 프로젝트에는 들어가지 않습니다.

# 문제가 생겼을 때

- 키를 눌러도 에디터가 반응하지 않으면 게임이 입력을 받고 있는 것입니다. {keys:release_game_input} 키로 되찾습니다.
- 오류는 Output Log에 빨간색으로 나옵니다.
  AI Chat에 물어보면 AI가 로그를 직접 읽습니다.
- PrintScreen 키는 화면을 captures 폴더와 클립보드에 저장합니다.
