# 런타임 게임 UI 구현 방식 조사 (Unity · Unreal · Godot · Bevy · RmlUi · Noesis · Gameface · 서브컬처 게임)

> 기준: PlanaEngine `main` e69a237.
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> 당시 ROADMAP은 `RmlUi`(MIT)를 `plana::ui` 백엔드로 정해 두었고, 앞선 조사("런타임 게임 UI 라이브러리 대안 조사" 스레드)는 상용 대안(Coherent Gameface, NoesisGUI, Ultralight)의 라이선스·출시작·AI 적합성을 비교했습니다.
> 이 문서는 **라이브러리 선택을 반복하지 않고**, 각 엔진·라이브러리가 UI를 **어떤 구조로** 만드는지 비교해서 `plana::ui`가 RmlUi 위에 무엇을 직접 만들어야 하는지 정리합니다.

## 0. 범위와 출처 표기

**비교 대상**: Unity UI Toolkit·uGUI, Unreal UMG/Slate + Common UI + UMG Viewmodel, Godot Control 노드, Bevy UI 0.20(ECS 기반), RmlUi 6.3, NoesisGUI 4.0.1, Coherent Gameface, Dear ImGui(DevTools 전용), 그리고 서브컬처(가챠·리듬) 게임의 애니메이션 UI 제작 사례.

**비교 축**: 유지(retained)/즉시(immediate) 모드, 레이아웃 모델, 데이터 바인딩, 애니메이션·트윈, 텍스트·CJK 폰트, 2D-in-3D(월드 공간 UI), 입력·게임패드, ECS 적합성, AI 에이전트 친화성(AI가 고칠 수 있는 선언적 파일, 자동 테스트), 라이선스.

**Plana 쪽 기준**: `main` e0e48e4의 ROADMAP의 타임라인·오디오 클럭, 틱 스냅샷 리와인드, `plana::ui`, ARCHITECTURE 3.4(`UiSync → UiDrawList`, `UiOverlayPass`), `OverlayDrawList`(지금 `engine/core/include/plana/core/UiDrawList.h`의 `core::UiDrawList`), `plana::platform::InputActionMap`/`InputFrame`, 에이전트 명령(`world_query`, `render_capture`, `sim_step` 등).

**출처 표기**
- **[문서]**: 공식 문서·README·공식 블로그·발표 보도 원문을 이번에 읽고 확인한 내용.
- **[소스]**: 저장소 파일(Plana 소스, vcpkg 포트, 공개 저장소 문서 원본)에서 확인한 사실.
- **[추론]**: 위 사실과 Plana 구조에서 이끌어 낸 판단.
- **[미확인]**: 일반적으로 알려져 있지만 이번에 원문을 읽지 못한 내용.
  결정 근거로 쓰기 전에 확인이 필요합니다.

---

## 1. 결론 요약

> **현재 결정**: `plana::ui`는 RmlUi를 쓰지 않고 자체 ECS UI로 만듭니다.
> 게임 UI와 DevTools가 같은 UI 기반을 쓰게 하려면 도킹·텍스트 입력·긴 목록이 필요한데 RmlUi에는 없고, AI가 다루는 방식을 씬과 같은 엔티티·컴포넌트·JSON 하나로 맞추기 위해서입니다.
> UI 엔티티는 게임 `World`와 분리된 UI 전용 월드에 두어 아래 3.4절의 리와인드 문제를 피합니다.
> 아래 RmlUi 관련 결론은 비교 기록이고, 화면 스택·입력 라우팅·UI 액션 경로·AI 검증 도구(1, 2, 7번)는 자체 UI에도 그대로 적용합니다.
> 결정 원본은 [ROADMAP.md](../ROADMAP.md)의 Runtime UI 마일스톤입니다.

**RmlUi 선택은 유지해도 됩니다.
다만 RmlUi는 "HTML/CSS 렌더러 + 레이아웃 + 바인딩"까지만 주고, 게임 UI 프레임워크로 필요한 나머지는 `plana::ui`가 직접 만들어야 합니다.**
다른 엔진들을 보면 그 "나머지"가 오히려 게임 UI 품질을 좌우합니다.

`plana::ui`에 추가로 필요한 것(전부 [추론], 근거는 각 절):

1. **화면 스택과 입력 라우팅 계층** (Unreal Common UI의 Activatable Widget 스택, Drecom의 레이어 스택과 같은 역할).
   화면마다 입력 모드(Menu/Game/All)와 초기 포커스를 선언하고, 닫히면 이전 포커스로 돌아갑니다.
   RmlUi에는 이 개념이 없습니다.
2. **UI 동작은 입력 액션으로만 시뮬레이션에 들어간다**는 규칙.
   UI 버튼이 게임 상태를 직접 바꾸지 않고 `InputActionMap`과 같은 경로의 액션/명령으로 다음 틱에 들어가야 리와인드·리플레이와 Headless 테스트가 깨지지 않습니다.
3. **단방향 뷰모델 스냅샷**.
   `UiSync`가 월드에서 읽은 값을 뷰모델 구조체에 쓰고, 바뀐 필드만 RmlUi `DirtyVariable`로 알립니다.
   UI 트리를 ECS 엔티티로 만들지 않습니다(Bevy 방식 비채택).
4. **`UiDrawList` 확장**.
   지금 `OverlayDrawList`는 위치·UV·색 + 사각 시저만 담아서 RmlUi의 "기본 렌더링"만 됩니다.
   서브컬처 UI에 필요한 그라디언트, 둥근 모서리 마스크, 블러·글로우·드롭섀도, 3D 기울임은 RmlUi의 선택 기능(변환, 클립 마스크, 레이어·필터, 셰이더)을 렌더 백엔드가 구현해야 켜집니다.
5. **UI 애니메이션 두 갈래**.
   상태 전환 모션은 RCSS `@keyframes`/`transition`, 디자이너가 키프레임으로 만든 연출은 Lottie(RmlUi `lottie` 플러그인)로 받습니다.
   캐릭터 일러스트 애니메이션(Spine·Live2D)은 범위 밖으로 두고, 3D 캐릭터는 오프스크린 렌더 타깃으로 UI에 넣습니다.
6. **CJK 텍스트 대응**.
   RmlUi 기본 폰트 엔진은 FreeType 비트맵 아틀라스이고, `word-break: normal`은 공백에서만 줄을 바꿉니다.
   한국어는 문제없지만 일본어·중국어는 `break-all`이 필요하고 금칙 처리는 없습니다.
   큰 제목 확대 연출용 SDF와 HarfBuzz 셰이핑은 나중에 커스텀 폰트 엔진으로 붙일 수 있게 경계만 남깁니다.
7. **AI 검증 도구**.
   에이전트 명령 `ui.query`/`ui.focus`/`ui.activate`/`ui.capture`, 그리고 "모든 `.rml`/`.rcss`를 로드해서 RmlUi 경고가 하나라도 나오면 실패"하는 CI 린트.
   AI가 RmlUi가 지원하지 않는 CSS를 쓰는 실수를 이걸로 잡습니다.
8. **UI 시계를 시뮬레이션 시계와 분리**하고 Headless에서는 주입 가능한 고정 시계를 씁니다.
   일시정지 메뉴는 시뮬레이션이 멈춰도 움직여야 하고, Golden Image 테스트는 애니메이션 중간 프레임을 결정적으로 찍어야 하기 때문입니다.

라이브러리 교체 가능성(앞선 조사의 Gameface/Noesis 견적 건)은 위 1~3, 7, 8을 RmlUi API가 아닌 `plana::ui` 자체 계약으로 만들면 지켜집니다.
백엔드가 바뀌어도 화면 스택, 액션 경로, 뷰모델, 에이전트 명령은 그대로입니다[추론].

---

## 2. 한눈에 비교

| 축 | Unity UI Toolkit | Unity uGUI | Unreal UMG+Common UI | Godot Control | Bevy UI 0.20 | RmlUi 6.3 | NoesisGUI 4.0 | Gameface | Dear ImGui |
|---|---|---|---|---|---|---|---|---|---|
| 모드 | 유지(시각 트리) | 유지(GameObject) | 유지(Slate 위젯 트리) | 유지(노드 트리) | 유지(ECS 엔티티) | 유지(DOM) | 유지(XAML 트리) | 유지(DOM) | 즉시 |
| 정의 형식 | UXML + USS | 프리팹(바이너리성 YAML) | `.uasset` 블루프린트 | `.tscn` 텍스트 | Rust 코드 / BSN | `.rml` + `.rcss` | `.xaml` | HTML + CSS + JS | C++ 코드 |
| 레이아웃 | Flexbox | RectTransform 앵커 + 레이아웃 그룹 | Slate 패널(박스·그리드·캔버스) | 앵커·오프셋 + 컨테이너 | Taffy: Flex·Grid·Block | CSS2 + Flexbox | WPF 패널 | HTML/CSS [미확인 범위] | 즉시 배치 |
| 데이터 바인딩 | 런타임 바인딩(모드 4종) | 없음(코드) | UMG Viewmodel(베타) | 없음(시그널·코드) | 없음(시스템) | 데이터 모델(MVC) | MVVM | `data-bind-*` | 없음 |
| 애니메이션 | USS 전환 | Animator·Timeline 키프레임 | UMG 애니메이션 [미확인] | AnimationPlayer·Tween [미확인] | 없음(직접 구현) | RCSS 키프레임·전환 + C++ `Animate` | Storyboard·VisualState | CSS 애니메이션 [미확인] | 없음 |
| 게임패드 | 입력 시스템 지원(상세 미기재) | 내비게이션 [미확인] | Common UI 라우팅 + 가상 커서 | 포커스 이웃 + `ui_*` 액션 | `bevy_input_focus` | `nav-*` 속성 | 게임패드 입력 API | [미확인] | 키보드·패드 내비 [미확인] |
| 월드 공간 | 지원 | 지원 | 위젯 컴포넌트 [미확인] | SubViewport [미확인] | [미확인] | 없음(3D 변환만) | 3D·VR·월드 내 | 3D 변환·카메라 캡처 | 없음 |
| 라이선스 | 엔진 포함 | 엔진 포함 | 엔진 포함 | MIT | MIT/Apache-2.0 | MIT | 상용 | 상용 | MIT |

표의 각 칸 근거는 3절에 있습니다.
[미확인]은 이번에 원문을 읽지 못한 칸입니다.

---

## 3. 엔진·라이브러리별 구조

### 3.1 Unity: UI Toolkit과 uGUI

- [문서] UI Toolkit은 "웹 기술에서 영감을 받은" 시스템으로 구조는 UXML, 스타일은 USS로 정의하며, 둘 다 C# 코드보다 권장됩니다.
  유지 모드로 시각 트리를 메모리에 유지하고, 레이아웃은 "CSS Flexbox 모델 기반 레이아웃 엔진"입니다.
  UI Debugger와 UI Builder가 있습니다.
- [문서] 런타임 데이터 바인딩: 임의의 C# 객체 속성을 컨트롤 속성에 묶습니다.
  데이터 소스, 데이터 소스 경로, 바인딩 모드(TwoWay 기본, ToTarget, ToSource, ToTargetOnce)가 있고, 갱신 시점은 매 프레임, 변경 감지 시, 명시적 `MarkDirty` 중 고릅니다.
  자식은 부모의 데이터 소스를 물려받습니다.
  버전 해시(`IDataSourceViewHashProvider`)와 속성 변경 알림(`INotifyBindablePropertyChanged`)으로 매 프레임 갱신 비용을 줄입니다(이 부분은 요약본에서 읽음).
- [문서] Unity 자신의 비교표는 **런타임 UI 권장을 아직 uGUI**로, UI Toolkit을 대안으로 둡니다. uGUI만 가진 기능으로 씬 내 저작, 직렬화된 이벤트, **Animation Clip·Timeline 연동**을 꼽고, "키프레임 애니메이션이 필요한 UI"에는 uGUI가 자주 쓰인다고 적습니다.
  UI Toolkit만 가진 기능은 데이터 바인딩, 전환 애니메이션, 유연한 레이아웃, 전역 스타일, SVG, RTL, 이모지입니다.
- [문서] Timberborn(13인 팀) 사례: uGUI에서는 아이콘 재정렬이 레이아웃을 깨고, 사람이 읽을 수 없는 프리팹 때문에 "매주 여러 건의 병합 충돌"이 났습니다.
  UI Toolkit으로 옮긴 뒤 프로토타이핑이 "며칠에서 몇 시간"으로 줄고, 병합 충돌이 0건이 됐다고 합니다. 12개 언어 전환 시 레이아웃 문제를 UI Debugger로 잡았습니다.
- **Plana 시사점** [추론]: 텍스트 선언 형식은 병합·AI 편집에 확실히 유리합니다(Timberborn).
  그러나 Unity조차 "디자이너가 키프레임으로 만드는 UI 연출"은 선언형 시스템으로 아직 못 옮겼습니다.
  서브컬처 UI는 바로 그 연출이 핵심이라, Plana는 RmlUi에 **별도의 키프레임 연출 경로**(5.3절)를 붙여야 합니다.

### 3.2 Unreal: Slate, UMG, Common UI, UMG Viewmodel

- [문서] Common UI는 "Slate/UMG 프레임워크의 확장"으로, Slate의 입력 체계 위에 입력 라우팅을 얹습니다.
  푸는 문제는 네 가지입니다: 위 레이어가 있으면 아래 UI가 반응하지 않게 하기, PC 마우스와 콘솔 방향 내비게이션 동시 지원, 팝업이 닫힐 때 포커스 복원, 콘솔별 버튼 아이콘.
- [문서] 구조: **활성화된 Activatable Widget만** 입력 노드 트리를 이룹니다.
  매 틱 입력은 가장 위에 그려진 트리의 루트로 가고, 각 노드는 자기 핸들러를 확인한 뒤 가장 위 자식으로 넘깁니다.
  위젯은 `GetDesiredInputConfig`로 입력 모드(Menu/Game/All)·마우스 캡처·커서 숨김을 선언하고, 비활성화되면 이전 설정이 복원됩니다.
  활성화 시 포커스 대상은 `GetDesiredFocusTarget`으로 지정하라고 "강력히 권장"합니다.
  모든 위젯을 비활성화하면 입력이 잠길 수 있다는 경고도 있습니다.
- [문서] 게임패드는 **보이지 않는 가상 커서**로 처리합니다.
  포커스된 위젯 중앙으로 커서를 옮겨 호버 효과가 패드에서도 나오고, Accept 키는 바인딩된 액션이 없으면 가상 클릭이 됩니다.
  즉, 마우스용으로 만든 UI가 패드에서도 그대로 동작하게 하는 설계입니다.
- [문서] UMG Viewmodel(베타, "출시에 주의"): 뷰모델 클래스의 `FieldNotify` 속성이 바뀔 때만 위젯을 갱신해서 기존 속성 바인딩(매 프레임 폴링)보다 효율적이라고 설명합니다.
  바인딩 방향은 OneTime, OneWay(→위젯), OneWay(→뷰모델), TwoWay.
  C++에서는 브로드캐스트를 직접 호출해야 하고, 배열은 추가·삭제·이동 알림을 직접 만들어야 합니다.
  기존 속성 바인딩은 프로젝트 설정에서 금지하라고 권장합니다.
- **Plana 시사점** [추론]: Unreal은 렌더링·레이아웃(Slate/UMG) 위에 **입력 라우팅·화면 스택(Common UI)** 과 **바인딩(Viewmodel)** 을 별도 계층으로 얹었습니다.
  RmlUi는 Slate/UMG 자리에 해당하므로 Common UI 자리를 `plana::ui`가 채워야 합니다(5.1절).
  바인딩도 "바뀐 것만 알림"이 Unreal·Unity 공통 결론입니다.

### 3.3 Godot: Control 노드

- [소스] (godot-docs 저장소 원문) 레이아웃은 두 단계입니다.
  컨트롤마다 네 방향 **앵커**(부모 기준 0~1 위치)와 **오프셋**(앵커로부터 픽셀 거리)으로 배치하고, 복잡한 UI는 **컨테이너**가 자식 배치를 넘겨받습니다(자식은 위치 지정 권한을 잃음).
  자식은 Fill, Expand, Shrink Begin/Center/End, Stretch Ratio 같은 크기 플래그로 컨테이너와 협상합니다.
  HBox/VBox, Grid 등 여러 컨테이너가 있습니다.
- [소스] 포커스: 모든 Control이 포커스를 가질 수 있고, `focus_mode`(All/Click/None)와 네 방향 + Next/Previous **포커스 이웃**을 노드별로 지정합니다.
  이웃이 없으면 엔진이 다음 컨트롤을 추측하는데, 복잡한 UI에서는 의도치 않게 움직일 수 있다고 경고합니다.
  씬 시작 시 `grab_focus()`로 초기 포커스를 코드로 잡아야 패드 입력이 동작합니다.
  `ui_up`·`ui_focus_next` 같은 **UI 전용 입력 액션**이 있고, 이 액션을 게임플레이 코드에 쓰지 말라고 경고합니다.
- [소스] 입력 전파 순서: `_input` → Control `_gui_input`(`mouse_filter`로 전파 제어) → `_shortcut_input` → `_unhandled_key_input` → `_unhandled_input` → 3D 물리 피킹.
  게임플레이 입력은 GUI가 먼저 가로챌 수 있도록 `_unhandled_input`에 두라고 권장합니다.
- [추론] UI가 `.tscn` 텍스트 씬으로 저장돼 AI가 읽고 고칠 수 있지만, 노드 경로·리소스 ID가 섞인 형식이라 HTML/CSS만큼 모델이 익숙하지는 않습니다.
- **Plana 시사점** [추론]: "UI 액션과 게임플레이 액션을 분리하고, UI가 먼저 먹고 남은 입력만 게임으로" 라는 Godot 규칙은 Plana `InputActionMap`에 그대로 옮길 만합니다.
  초기 포커스를 빠뜨리면 패드가 먹통이 되는 함정도 RmlUi에 똑같이 있으므로(5.1절) 화면 스택이 자동으로 잡아 줘야 합니다.

### 3.4 Bevy UI: ECS 엔티티로 만든 UI

- [소스] `bevy_ui` 0.20.1: UI 노드는 `Node` 컴포넌트를 가진 엔티티이고, `Node`는 `ComputedNode`, `BackgroundColor`, `BorderColor`, `FocusPolicy`, `ScrollPosition`, `ZIndex` 등을 required component로 끌고 옵니다.
  레이아웃은 `PostUpdate`의 `ui_layout_system`이 매 프레임 바뀐 엔티티만 **Taffy**(MIT, CSS Block·Flexbox·Grid 구현) 트리에 동기화하고 계산 결과를 `ComputedNode`에 다시 씁니다.
- [문서] 포커스는 별도 크레이트 `bevy_input_focus`(0.20.1)가 `InputFocus` 리소스, 탭·방향 내비게이션, 포커스 이벤트를 주지만 "UI 위젯과의 연동은 제공하지 않는다"고 명시합니다.
  위젯은 `bevy_ui_widgets`(헤드리스)와 `bevy_feathers`(에디터용 스타일 위젯)로 따로 늘려 가는 중입니다(0.19~0.20).
  UI 코드 가독성 때문에 0.19에서 BSN(`bsn!` 매크로)이 들어왔고, `.bsn` 파일 로더는 0.19에 아직 포함되지 않았습니다.
  텍스트는 0.19에서 cosmic_text에서 parley로 옮겼고, IME·양방향 텍스트를 지원하는 `EditableText`가 생겼습니다.
- [문서] 0.19·0.20 릴리스 글에는 UI 애니메이션 기능이 언급되지 않습니다.
- **Plana 시사점** [추론]: Bevy는 "UI도 ECS"를 택한 대가로 레이아웃 동기화, 포커스, 위젯, 선언 형식(BSN), 텍스트 엔진을 몇 년에 걸쳐 하나씩 직접 만들고 있습니다.
  Plana는 1인 + AI 팀이고 이미 RmlUi가 이것들을 다 주므로, **UI 트리를 ECS 엔티티로 만들 이유가 없습니다.**
  또한 Plana의 리와인드는 월드 스냅샷 기준인데, UI 요소가 엔티티면 메뉴 열림 상태까지 리와인드 대상이 되는 문제가 생깁니다.
  ECS와의 접점은 "읽기 전용 추출(UiSync) + 액션 반환"으로 좁히는 게 맞습니다(5.2절).

### 3.5 RmlUi 6.3 (조사 당시 기준선)

- [소스] vcpkg 포트 `rmlui` 6.3, MIT.
  기본 기능 `freetype`, 선택 기능 `lottie`(rlottie), `svg`(lunasvg), `lua`.
  릴리스 6.3에서 RCSS 사용자 정의 속성·`var()`, DX11/DX12·Wayland 백엔드, `@font-face`, `nav: tree-order`가 추가됐습니다[문서].
- [문서] 성격: HTML/CSS 유사 파일을 "버텍스, 인덱스, 드로우 명령으로 바꿔 주고, 렌더러는 직접 가져오는" 라이브러리입니다.
  백그라운드에서 돌지 않고 `Context::Update()`/`Render()` 호출로만 동작합니다.
  CSS2 대부분 + Flexbox, 미디어 쿼리, border-radius, 사용자 정의 속성, box-shadow, mask-image, 그라디언트, filter/backdrop-filter를 지원합니다.
  CSS Grid와 표 지원 여부는 이번에 읽은 문서에 없습니다.
- [문서] **데이터 바인딩**: MVC 데이터 모델.
  C++에서 `CreateDataModel` → `Bind("name", &var)`로 변수 포인터를 묶고, RML에서 `{{expr}}`, `data-if`, `data-for`, `data-class-*`, `data-style-*`, `data-attr-*`, `data-value`(양방향), `data-event-*`를 씁니다.
  값이 바뀌면 C++에서 `DirtyVariable("name")`을 호출합니다.
  제약: **최상위 변수 단위로만 더티 처리**(배열 원소·멤버 단위 불가), `data-for` 안에서 문서 구조를 바꾸면 크래시 가능, 연결 후 추가한 `data-` 속성은 무시, const 객체·멤버 함수·상속 멤버 미지원.
- [문서] **애니메이션**: RCSS `@keyframes`/`animation`과 `transition`(클래스·의사 클래스가 붙거나 떨어질 때만), 트윈 함수 back·bounce·elastic·cubic 등 11종 × in/out/in-out, C++ `Element::Animate`/`AddAnimationKey`, 함수 포인터로 커스텀 트윈. box-shadow는 애니메이션 불가. 3D 변환(`rotate3d`, `perspective`, `matrix3d`)과 보간을 지원하지만 변환은 클리핑에 영향을 주지 않습니다.
- [문서] **렌더 인터페이스**: 필수는 지오메트리 컴파일·렌더(삼각형, 픽셀 좌표), 텍스처 로드·생성(RGBA8), 사각 시저뿐입니다.
  선택 기능은 클립 마스크(Set/SetInverse/Intersect, 변환된 요소·둥근 모서리·box-shadow에 필요), 변환 행렬, **레이어**(`PushLayer`/`CompositeLayers`/`PopLayer`, 합성 직전 필터 적용), 레이어를 텍스처·마스크로 저장, **필터**(opacity, blur, drop-shadow, brightness, contrast, invert, grayscale, sepia, hue-rotate, saturate), **셰이더**(linear/radial/conic gradient, 사용자 `shader` 데코레이터)입니다.
  프리멀티플라이드 알파, sRGB 규약입니다.
- [문서] **데코레이터**: image, tiled-*, ninepatch, 각종 gradient, shader, text(폰트 아이콘).
  **폰트 효과**: glow, outline, shadow, blur(RmlUiDoc 원본 `font_effects.md`[소스]).
- [문서] **텍스트**: 기본 폰트 엔진은 FreeType이고 교체 가능합니다.
  로컬라이즈는 모든 텍스트를 UTF-8로 받고 `TranslateString()`으로 번역 문자열을 돌려주는 구조입니다.
  셰이핑·RTL·CJK는 로컬라이즈 문서에 언급이 없고, HarfBuzz는 샘플 빌드 의존성으로만 보입니다.
  [소스] 기본 폰트 엔진 코드는 문자 단위 커닝만 처리합니다.
  `word-break`는 `normal`(공백에서만 줄바꿈)·`break-all`·`break-word` 세 값입니다. 6.3 SDL 백엔드에 IME 지원이 추가됐습니다[문서].
- [문서] **내비게이션**: `nav-up/right/down/left` = `none | auto | tree-order | #id`.
  `auto`는 같은 스크롤 컨테이너 안에서 그 방향의 가장 가까운 탭 가능 요소로 이동하고, 문서는 `body`에 `nav: auto`를 권장합니다.
  이동 후 `:focus-visible`이 붙습니다.
  `tab-index`, `focus: none`(클릭도 차단), `drag` 속성이 있습니다.
- [문서] 런타임 시각 디버거가 있습니다.
  **핫 리로드 기능은 문서에 명시돼 있지 않습니다**(문서 재로드는 직접 구현)[추론].
- [문서] 출시 사례(README 갤러리): The Thing: Remastered(Nightdive), Killing Time: Resurrected, ROSE Online, TruckersMP 등.
  뒤의 일부는 요약본에서 읽어 확실도가 낮습니다.

### 3.6 NoesisGUI 4.0.1 (상용, XAML)

- [문서] 최신 4.0.1. 4.0.0에서 Blend를 대체하는 **Noesis Studio**가 나왔고, Inspector가 리플렉션 속성·이벤트 추적·데이터 브레이크포인트·VS Code 소스 이동을 갖췄습니다.
  뷰모델 바인딩 자료구조가 더 효율적으로 바뀌었습니다.
- [문서] 연동 구조: 앱이 `RenderDevice` 구현을 제공하고, 매 프레임 `view->Update(전역시간)` → `UpdateRenderTree()` → `RenderOffscreen()` → 메인 타깃에서 `Render()`.
  `Update`가 프레임 스냅샷을 만들고 렌더 스레드가 소비하는 구조라, Plana의 Sync → 읽기 전용 스냅샷 패턴과 같은 모양입니다.
- [문서] XAML 핫 리로드는 바뀐 부분만 실행 중인 앱에 보내 UI 상태를 유지합니다.
  Profile 구성에서만 동작하고 Release에서는 컴파일 단계에서 빠집니다.
- [문서] 제품 페이지: MVVM, 스타일·스킨, 원본 폰트 파일 기반 벡터 렌더링, 가변 폰트, **평면·3D 공간·VR·월드 내 UI와 렌더 텍스처**, RTL, **Lottie·Rive 연동**.
- [미확인] Vulkan 백엔드는 4.0.1 변경 기록에 "Vulkan VR 셰이더 수정"으로만 등장하고, 공식 지원 백엔드 목록은 이번에 찾지 못했습니다(앞선 조사와 같은 상태).

### 3.7 Coherent Gameface (상용, HTML/CSS/JS)

- [문서] 데이터 바인딩은 `data-bind-value`, `data-bind-for`, `data-bind-if`, `data-bind-class`, `data-bind-style-*`, `data-bind-[event]` 속성이고, C++에서 `view->CreateModel("name", &obj)`와 `CoherentBind`로 타입을 등록한 뒤 `synchronizeModels` 시점에 동기화합니다.
  바뀐 원소만 보내는 정밀 갱신 핸들, 가상 리스트, 관찰 가능 모델이 있습니다(Prysm 문서 기준, Gameface도 같은 체계라고 알려짐[미확인]).
  RmlUi 바인딩과 문법이 매우 비슷해서 **RmlUi로 만든 화면을 나중에 Gameface로 옮기는 비용이 낮을 가능성**이 있습니다[추론].
- [문서] 렌더러: DX11, DX12, OpenGL, GLES2/3, Metal, 콘솔 API 또는 직접 구현.
  기능 페이지에 Vulkan은 없습니다. 2D/3D 변환, 필터·블렌드 모드, 투명 비디오, 게임 내 카메라 캡처를 UI에 넣는 기능, 실행 중 수정 가능한 개발자 도구와 파일 변경 자동 리로드를 내세웁니다.
  SDK가 "스스로 스레드를 만들지 않는다"고 적혀 있습니다.
- [미확인] 지원 CSS 속성 표는 이번에 열리지 않았습니다.
  앞선 조사에서 "CSS 일부만 지원"이라고 정리한 부분은 그대로 유효합니다.

### 3.8 Dear ImGui (DevTools 전용 유지)

- [문서] README는 즉시 모드가 사용자 쪽 상태 중복·동기화를 줄이는 방식이라고 설명하고, **"일반 사용자용 UI가 아니라"** 콘텐츠 제작 도구와 시각화·디버그 도구용이라고 명시합니다.
  완전한 국제화(RTL, 양방향, 셰이핑)와 접근성은 지원하지 않는다고 적혀 있습니다.
  MIT, Vulkan 백엔드 공식 포함.
- **Plana 시사점**: ARCHITECTURE가 이미 정한 "ImGui = `plana::devtools` 전용" 분리를 그대로 유지합니다.
  다만 둘이 같은 `OverlayDrawList` 경로를 공유하므로, 5.4절에서 `UiDrawList`를 확장할 때 ImGui 쪽을 깨지 않게 별도 타입으로 나누는 것이 안전합니다[추론].

### 3.9 서브컬처(가챠·리듬) 게임은 UI를 어떻게 만드나

이번에 원문을 읽은 발표 보도는 다섯 건이고, 한 건(학원 아이돌마스터 UI 연출, CEDEC+KYUSHU 2026)은 페이지를 열지 못했습니다.

- [문서] **섀도우버스(Cygames, CEDEC 2017)**: Unity.
  캐릭터 애니메이션은 Spine, 이펙트는 Unity 파티클.
  Spine에 마스크 기능이 없어 **스텐실 셰이더 한 쌍**으로 캐릭터를 잘랐습니다.
  **UI 모션은 키프레임 툴이 아니라 디자이너가 C#으로 작성**했는데, 이동은 iTween, 색은 NGUI 트윈, 대기는 코루틴이었습니다.
  타이밍 조정 때문에 디자이너에게도 코드 능력이 필요하다고 했습니다.
  리더 연출 약 50프레임, 진화 약 80프레임(30프레임째 카드 회전), 파티클은 크기·개수가 주 비용이라 텍스처 수를 283→210개로 줄였습니다.
- [문서] **프린세스 커넥트!
  Re:Dive(Cygames, CEDEC 2018)**: 디자이너가 **Adobe Animate CC**로 UI 애니메이션 프로토타입을 만들고, 사내 툴 "FlashToUnity"로 Unity에 옮겼습니다("코딩이 기본적으로 불필요").
  초기에는 저충실도로 화면 흐름을, 중후반에는 고충실도로 전환·손맛을 검증했고, UI 애니메이션 프리셋 묶음을 만들어 속도를 냈습니다.
  기능마다 기본 화면 하나 + 파생 기능은 팝업이라 플레이어가 위치를 잃지 않게 했습니다.
- [문서] **프로젝트 세카이(Colorful Palette, CEDEC 2024)**: Unity. 200개 이상 화면, 300개 이상 다이얼로그를 리뉴얼하면서 **UI 디자이너가 직접 Unity에서 구현**하도록 주 1시간씩 반년 교육했고, 표시 버그 대응 속도가 약 3배가 됐다고 합니다.
  기술 후반부는 보도에서 생략됐습니다.
- [문서] **다비스타(Drecom, CEDEC 2017)**: cocos2d-x.
  디자이너가 CocosStudio로 레이아웃(`.csb`)을 만들고, 엔지니어가 동작을 붙였습니다.
  한 씬 안의 **레이어 스택**(`addFront`/`remove`/`replace`)을 싱글턴 컨트롤러가 관리하고, 레이어끼리 직접 부르지 않고 `onLoaded`/`onBack`/`onClick` 이벤트를 받습니다.
  각 레이어가 뒤쪽 레이어의 표시·터치 여부를 결정합니다.
  **등장·퇴장 애니메이션은 디자이너가 레이아웃 데이터에 넣으면 자동 재생**됩니다.
  통신 중 레이어(1초 뒤 표시, 터치 차단)와 공통 오류 다이얼로그도 프레임워크에 있었습니다.
- [문서] 원신 콘솔 개발 발표(Unity Dojo)는 렌더링만 다루고 UI 내용이 없었습니다.
- [미확인] 그 밖에 널리 알려진 관행: Unity 서브컬처 게임 다수가 uGUI + DOTween(또는 Animator/Timeline)을 쓰고, 캐릭터 일러스트는 Live2D Cubism이나 Spine, 가챠 연출은 Timeline + 파티클 + 3D 모델 렌더 텍스처로 만든다는 점.
  이번에 원문으로 확인하지 못했습니다.

**공통 패턴** [추론]:
1. **레이아웃과 모션은 디자이너 데이터, 화면 전환 규칙은 프레임워크 코드.**
   다비스타는 등장·퇴장 모션을 레이아웃 데이터에, 프리코네는 Animate 결과물을, 프로세카는 디자이너가 직접 엔진에서 만지는 방식으로 갔습니다.
   Plana에서 "디자이너" 자리는 AI 에이전트이므로, 모션도 AI가 편집할 수 있는 텍스트 데이터(RCSS 키프레임, Lottie JSON)여야 합니다.
2. **화면 스택(레이어 스택) + 이벤트 기반 통신**이 기본 뼈대입니다(다비스타, Common UI와 같은 결론).
3. **스텐실 마스크, 파티클, 그라디언트, 블룸 같은 셰이더 효과가 UI 품질의 상당 부분**입니다(섀도우버스).
   사각 시저와 텍스처만 그리는 UI 렌더러로는 부족합니다.
4. 동작 타이밍은 프레임 단위로 조율됩니다(섀도우버스 50/80프레임).
   리듬 게임 UI는 여기에 음악 동기화가 더해지므로 Plana 오디오 클럭과 연결할 여지가 있습니다.

---

## 4. 축별 정리

| 축 | 다른 엔진들의 답 | Plana에 맞는 답 [추론] |
|---|---|---|
| 유지 vs 즉시 | 출시용 UI는 모두 유지 모드. 즉시 모드는 ImGui처럼 도구용 | RmlUi(유지) 게임 UI + ImGui(즉시) DevTools 분리 유지 |
| 레이아웃 | Flexbox가 사실상 표준(Unity UI Toolkit, Bevy/Taffy, RmlUi). Godot·uGUI는 앵커 + 컨테이너 | RmlUi Flexbox + 절대 배치. 해상도 대응은 미디어 쿼리 + `dp` 단위 [미확인: `dp` 단위 상세] |
| 데이터 바인딩 | 바뀐 것만 알리는 방식으로 수렴(Unity 버전 해시, Unreal FieldNotify, Gameface 정밀 갱신) | `UiSync`가 뷰모델 구조체를 채우고 이전 프레임과 비교해 바뀐 최상위 변수만 `DirtyVariable` (5.2) |
| 애니메이션 | 상태 전환은 CSS류 전환, 연출은 키프레임 툴(uGUI Animator, Animate, After Effects) | RCSS 전환·키프레임 + Lottie 연출 + C++ `Animate`는 숫자 카운트업 등 동적 값만 (5.3) |
| 텍스트·CJK | Unity·Noesis는 폰트 폴백·RTL·가변 폰트, Bevy는 parley로 교체, ImGui는 셰이핑 미지원 | FreeType 아틀라스 + Noto CJK 폴백, 일본어·중국어 `word-break: break-all`, 셰이핑·SDF는 교체 가능한 폰트 엔진 경계로 보류 (5.5) |
| 2D-in-3D | Unity 둘 다, Noesis(3D·VR·월드), Gameface(3D 변환·카메라 캡처) 지원 | 처음에는 3D 변환 기울임 + 3D 씬을 UI에 넣는 오프스크린 RT까지. UI를 월드 쿼드에 붙이는 것은 나중 [추론] |
| 입력·게임패드 | Common UI 가상 커서·입력 설정 스택, Godot 포커스 이웃·UI 전용 액션 | RmlUi `nav-*` + 화면 스택이 초기 포커스·복원 담당, UI 전용 액션 세트 (5.1) |
| ECS 적합성 | Bevy만 UI를 ECS로, 나머지는 별도 트리 | UI는 ECS 밖. 접점은 `UiSync`(읽기)와 `UiAction`(쓰기) 두 개 (5.2) |
| AI 친화성 | Timberborn: 텍스트 형식이 병합 충돌을 없앰. HTML/CSS가 학습 데이터 최다 | `.rml`/`.rcss`/`.json` 전부 텍스트, CI 린트, 에이전트 UI 명령 (5.6) |
| 라이선스 | RmlUi·Taffy·ImGui MIT, Noesis·Gameface 상용 | RmlUi 유지. rlottie·lunasvg 라이선스는 배포 패키지 고지 목록에서 확인 [미확인] |

---

## 5. Plana `plana::ui` 설계 제안

모두 [추론]입니다.
ROADMAP은 수정하지 않았고, 반영 여부는 결정이 필요합니다(6절).

### 5.1 화면 스택과 입력 라우팅

- `plana::ui::ScreenStack`: 화면(= RmlUi 문서 하나)을 `Push`/`Pop`/`Replace`.
  각 화면은 선언 파일에 다음을 적습니다.
  - `input_mode`: `menu`(게임 입력 차단) / `game`(UI는 표시만) / `all`.
    Common UI의 Menu/Game/All과 같은 의미.
  - `initial_focus`: 첫 포커스 요소 id.
    Godot·RmlUi 모두 초기 포커스가 없으면 패드가 동작하지 않으므로 스택이 Push 때 자동으로 잡습니다.
  - `modal`: 아래 화면의 입력 차단 여부(다비스타 "레이어가 뒤를 결정" 규칙).
- Pop하면 이전 화면의 마지막 포커스를 복원합니다(Common UI의 핵심 문제 3번).
- 입력 순서는 Godot과 같게: UI 스택이 먼저 `InputFrame`을 소비하고, 남은 입력만 게임플레이 `InputActionMap`으로 갑니다.
  UI 내비게이션 액션(`ui_up`, `ui_accept`, `ui_back` 등)은 게임 액션과 별도 세트로 두고 게임 코드에서 쓰지 않습니다.
- 마우스·패드 전환: 마지막 입력 장치를 뷰모델 변수(`input_device`)로 노출해서 RCSS가 버튼 아이콘·호버 스타일을 바꾸게 합니다.
  Unreal처럼 가상 커서를 만드는 대신 RmlUi `nav-*` + `:focus-visible`을 씁니다(RmlUi에 이미 있으므로).
- 공통 레이어(다비스타): 터치/클릭 이펙트, 토스트, 화면 전환 페이드, 로딩·통신 중 차단 레이어, 오류 다이얼로그는 엔진 기본 화면으로 제공합니다.

### 5.2 ECS 접점: `UiSync` 읽기, `UiAction` 쓰기

```
World(시뮬레이션 틱) --UiSync(읽기 전용)--> UiViewModel 구조체들 --diff--> RmlUi DirtyVariable
RmlUi data-event / 버튼 --> UiAction{name, args} 큐 --> 다음 틱 시작에 InputActionMap/게임 명령으로 소비
```

- **UI는 월드를 직접 바꾸지 않습니다.**
  `data-event-click="buy(item_id)"`는 C++ 콜백에서 `UiAction`을 큐에 넣을 뿐이고, 게임 모듈(`IGameModule`)이 다음 틱에 처리합니다.
  그래야 리와인드·리플레이가 "입력 + 액션 기록"만으로 재현되고, Headless 테스트에서 `ui.activate`로 같은 액션을 넣을 수 있습니다.
- **UI 상태는 스냅샷에 넣지 않습니다.**
  메뉴 열림·스크롤 위치는 표현 계층 상태입니다.
  리와인드 후 UI는 새 뷰모델로 다시 그려질 뿐입니다.
  예외로 세이브가 필요한 UI 설정(볼륨, 키 바인딩)은 게임 서비스 쪽 데이터로 둡니다.
- **뷰모델은 평평한 C++ 구조체 + Plana 리플렉션**으로 정의하고, 리플렉션으로 RmlUi `Bind`를 자동 생성합니다.
  RmlUi는 최상위 변수 단위로만 더티 처리가 되므로 큰 배열(인벤토리)은 별도 최상위 변수로 쪼갭니다.
  매 프레임 이전 값과 비교해 바뀐 변수만 `DirtyVariable`을 부르면 Unity·Unreal이 도달한 "바뀐 것만 갱신"과 같은 효과가 납니다.
- 뷰모델 스키마(이름·타입)를 `Inspect()` JSON으로 내보내면 AI가 `.rml`을 쓸 때 어떤 변수가 있는지 알 수 있습니다.

### 5.3 애니메이션: 세 갈래

| 용도 | 수단 | 근거 |
|---|---|---|
| 상태 전환(호버, 선택, 열림/닫힘, 등장/퇴장) | RCSS `transition` + `@keyframes`, 클래스 토글 | RmlUi 기본 기능. 다비스타의 "레이아웃 데이터에 넣으면 자동 재생"과 같은 역할 |
| 디자이너 키프레임 연출(가챠 결과, 랭크 업, 타이틀 로고) | Lottie(`rmlui[lottie]`) JSON | uGUI Animator·Animate CC 자리. Lottie는 텍스트(JSON)라 AI가 값 수정 가능. Noesis도 Lottie를 지원해 교체 시 재사용 가능성 |
| 동적 값(숫자 카운트업, HP 바 감소 지연) | C++ `Element::Animate` 또는 뷰모델 보간 | 값이 런타임에 결정되는 경우만 |

- 캐릭터 일러스트 애니메이션(Live2D·Spine)은 범위에서 뺍니다.
  둘 다 별도 런타임 라이선스가 있고[미확인: 최신 조건], Plana는 3D 툰 캐릭터 엔진이므로 **3D 캐릭터를 오프스크린 렌더 타깃으로 UI에 넣는 쪽**(ARCHITECTURE의 "미니맵 등 오프스크린 RenderTarget 바인딩")이 엔진 방향과 맞습니다.
- 리듬 게임 UI·공연 UI처럼 음악에 맞춰야 하는 모션은 타임라인의 오디오 클럭에서 UI 시간을 받아 오는 선택지를 열어 둡니다(UI 트랙을 타임라인에 추가하는 것은 결정 필요).
- **UI 시계**: RmlUi는 시스템 인터페이스에서 경과 시간을 받습니다[미확인: 6.3 API 이름].
  Plana는 이를 시뮬레이션 시간이 아닌 실시간 UI 시계로 공급해서 일시정지 중에도 메뉴가 움직이게 하고, Headless에서는 테스트가 시간을 직접 지정해 애니메이션 중간 프레임을 결정적으로 캡처합니다.

### 5.4 렌더링: `UiDrawList` 확장

[소스] 현재 `OverlayDrawList`는 `OverlayVertex{Position, Uv, ColorRgba8}` + 명령별 사각 시저 + 바인드리스 텍스처 인덱스입니다.
이것으로는 RmlUi 렌더 인터페이스의 **필수 기능만** 구현됩니다.

서브컬처 UI에서 자주 쓰는 표현과 필요한 RmlUi 선택 기능:

| 표현 | 필요 기능 | 구현 메모 [추론] |
|---|---|---|
| 기울인 패널, 카드 뒤집기 | 변환(`SetTransform`) | 명령별 4x4 행렬(또는 행렬 인덱스) 추가 |
| 둥근 모서리 + 내부 이미지 잘림, 캐릭터 실루엣 마스크 | 클립 마스크 | 스텐실 기반. 섀도우버스의 스텐실 마스크와 같은 원리 |
| 그라디언트 배경, 빛줄기 | 셰이더(gradient, `shader` 데코레이터) | Slang으로 UI 셰이더 몇 개 + 사용자 `shader` 이름 → Plana 셰이더 매핑 |
| 유리 패널 배경 흐림, 글로우, 드롭섀도 | 레이어 + 필터(blur, drop-shadow) | 오프스크린 레이어 RT 풀 + 합성 패스 |
| mask-image, 레이어를 텍스처로 | 레이어 저장 | 위와 같은 RT 풀 |

- 따라서 `UiDrawList`는 ImGui용 `OverlayDrawList`를 그대로 공유하지 말고, 위 명령(변환, 클립 마스크 연산, 레이어 Push/Composite/Pop, 필터·셰이더 핸들)을 담는 **별도 명령 스트림**으로 두는 편이 안전합니다.
  기존 "raw `Vk*` 비노출" 원칙은 그대로 지킵니다.
- 기능은 단계적으로 켤 수 있습니다: 1단계 필수 + 변환 + 클립 마스크, 2단계 셰이더(그라디언트), 3단계 레이어·필터(블러).
  RmlUi는 지원하지 않는 선택 기능을 쓰는 속성을 그리지 못할 뿐이므로 단계 사이에도 동작합니다[추론: 미지원 시 정확한 동작은 확인 필요].
- 비용: 블러·레이어는 UI 패스에서 추가 RT 왕복이 생깁니다. 60 FPS 조건(Runtime UI 완료 조건)에 맞춰 Golden 테스트 씬에 블러 패널을 넣고 `perf_inspect`으로 측정하는 항목을 두는 것이 좋습니다.

### 5.5 텍스트·CJK

- [추론] Stage 2 미니 게임 기준 한국어·영어·일본어를 가정하면, FreeType 기본 엔진 + Noto Sans CJK 폴백으로 시작할 수 있습니다.
  한국어는 띄어쓰기가 있어 `word-break: normal`로 충분하고, 일본어·중국어 텍스트 요소에는 `word-break: break-all`을 기본 스타일로 둡니다.
  금칙 처리(행두에 `、。` 금지 등)는 RmlUi에 없으므로 필요하면 커스텀 폰트 엔진에서 처리합니다.
- 외곽선·그림자·글로우는 RmlUi 폰트 효과로 충분합니다.
  다만 비트맵 아틀라스라 **크기별로 래스터라이즈**되므로, 큰 제목을 `transform: scale`로 확대하는 연출은 흐려질 수 있습니다.
  이 경우 처음부터 큰 크기로 렌더하고 축소하는 RCSS 관례로 우회하고, 필요성이 확인되면 MSDF 폰트 엔진을 RmlUi 폰트 엔진 인터페이스로 교체합니다.
- 아랍어 등 RTL은 Stage 2 범위 밖으로 봅니다.
  필요해지면 HarfBuzz 셰이핑 폰트 엔진이 필요합니다(Noesis·Unity UI Toolkit은 RTL 기본 지원).
- IME(이름 입력)는 RmlUi 6.3 SDL 백엔드에 추가됐지만 Plana는 자체 SDL3 플랫폼 계층을 쓰고 현재 `InputFrame.h`에는 IME·텍스트 조합 관련 필드가 없으므로[소스], 텍스트 입력·조합 중 문자열 이벤트를 `InputFrame`에 추가하는 작업이 필요합니다.
- CJK 폰트는 용량이 크므로 배포 패키징 쿠커에서 실제 사용 글자 + 상용 한자로 서브셋하는 항목을 고려합니다.

### 5.6 AI 에이전트 친화성과 자동 검증

당시 ROADMAP은 이미 DOM `Inspect()` 어설션과 HUD Golden Diff, 포커스 이동 테스트를 완료 조건으로 두고 있습니다.
다른 엔진 사례를 보면 다음을 더하면 좋습니다.

- **에이전트 명령** (DevTools 동작마다 에이전트 명령이 있어야 한다는 기존 규칙과 같은 맥락):
  - `ui.query {selector}` → 요소 id·클래스·계산된 박스·텍스트·표시 여부(JSON)
  - `ui.focus {selector}` / `ui.nav {direction}` → 포커스 이동 결과
  - `ui.activate {selector}` → 클릭/Accept와 같은 경로로 `UiAction` 발생
  - `ui.stack` → 현재 화면 스택과 각 화면의 입력 모드·포커스
  - `ui.capture` → UI만 또는 씬 + UI 캡처(기존 `render_capture` 확장)
- **CI 린트**: 모든 `.rml`/`.rcss`를 Headless로 로드해서 RmlUi 로그 경고(알 수 없는 속성, 파싱 오류, 바인딩되지 않은 변수)가 하나라도 나오면 실패시킵니다.
  AI는 브라우저 CSS를 학습했으므로 `display: grid`, `gap` 같은 RCSS 미지원 문법을 쓸 수 있는데, 이 린트가 그 실수를 즉시 잡아 줍니다.
  앞선 조사가 Gameface에 대해 걱정한 "CSS 일부만 지원" 문제는 RmlUi에도 똑같이 있습니다.
- **AGENTS 규칙 문서**: RCSS가 브라우저 CSS와 다른 점(트윈 함수 이름, `nav-*`, `font-effect`, `decorator`, 지원 단위)을 짧은 표로 AGENTS 쪽 참조 문서에 둡니다.
- **핫 리로드**: RmlUi에 기본 기능이 없으므로 파일 감시 → 문서 재로드를 `plana::ui`가 구현합니다.
  재로드 후 화면 스택·포커스·뷰모델은 유지합니다(Noesis가 "UI 상태 유지"를 핫 리로드 핵심으로 꼽은 것과 같은 이유).
- **결정적 Golden 테스트**: 고정 UI 시계(5.3), 고정 폰트 세트, 고정 해상도로 캡처합니다.

### 5.7 파일 배치(예시)

```
content/ui/
  screens/title.rml, title.rcss, title.screen.json   # screen.json: input_mode, initial_focus, modal
  common/theme.rcss                                   # 색·폰트·트윈 토큰(var())
  common/fonts/                                       # Noto CJK 서브셋(쿠킹 대상)
  motion/gacha_result.lottie.json                     # 키프레임 연출
games/<title>/ui/                                     # 게임별 화면
```

---

## 6. 결정이 필요한 항목

ROADMAP은 수정하지 않았습니다.
아래 항목을 Runtime UI 마일스톤에 반영할지 정해 주시면 ROADMAP·ARCHITECTURE를 고치겠습니다.

1. Runtime UI 핵심 산출물에 **화면 스택·입력 라우팅**(5.1)과 **UiAction 경로 규칙**(5.2) 추가 여부.
2. `UiDrawList`를 ImGui `OverlayDrawList`와 분리하고 **RmlUi 선택 렌더 기능(변환·클립 마스크·셰이더·레이어/필터)** 을 처음에 어디까지 구현할지(5.4).
   서브컬처 UI 표현력을 목표로 하면 최소 2단계(그라디언트)까지 권장합니다.
3. vcpkg `rmlui` 기능에 **`lottie`** 추가 여부(5.3).
   ROADMAP은 지금 `freetype`/`svg`만 적고 있습니다.
4. 에이전트 UI 명령과 RCSS CI 린트를 Runtime UI 완료 조건에 넣을지(5.6).
5. 앞선 조사의 상용 대안(Gameface 견적, Noesis Indie)과의 관계: 이 문서의 제안은 백엔드 독립 계층이라 어느 쪽을 골라도 유효합니다.
   백엔드 결정은 Runtime UI 착수 전까지 미뤄도 됩니다.

---

## 7. 출처

- Unity: [UI Toolkit 소개](https://docs.unity.com/en-us/engine/6000.6/manual/uitoolkits/uielements/introduction-ui-toolkit), [UI 시스템 비교](https://docs.unity.com/en-us/engine/6000.6/manual/uitoolkits/ui-system-compare), [데이터 바인딩 모범 사례](https://docs.unity.com/en-us/engine/6000.6/manual/best-practice-guides/bpg-uiad-index/data-binding), [런타임 바인딩 모드·갱신](https://docs.unity3d.com/2023.2/Documentation/Manual/UIE-runtime-binding-mode-update.html), [텍스트](https://docs.unity.com/en-us/engine/6000.6/manual/uitoolkits/uielements/uie-work-with-text), [Timberborn 사례](https://unity.com/resources/timberborn)
- Unreal: [Common UI 개요](https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-advanced-multiplatform-user-interfaces-with-common-ui-for-unreal-engine), [CommonUI 입력 기술 가이드](https://dev.epicgames.com/documentation/en-us/unreal-engine/commonui-input-technical-guide-for-unreal-engine), [CommonUI 입력 기초](https://dev.epicgames.com/documentation/en-us/unreal-engine/input-fundamentals-for-commonui-in-unreal-engine), [UMG Viewmodel](https://dev.epicgames.com/documentation/en-us/unreal-engine/umg-viewmodel-for-unreal-engine)
- Godot(godot-docs 저장소 원문): [gui_navigation](https://github.com/godotengine/godot-docs/blob/master/tutorials/ui/gui_navigation.rst), [gui_containers](https://github.com/godotengine/godot-docs/blob/master/tutorials/ui/gui_containers.rst), [size_and_anchors](https://github.com/godotengine/godot-docs/blob/master/tutorials/ui/size_and_anchors.rst), [inputevent](https://github.com/godotengine/godot-docs/blob/master/tutorials/inputs/inputevent.rst)
- Bevy: [bevy_ui ui_node.rs](https://docs.rs/crate/bevy_ui/latest/source/src/ui_node.rs), [bevy_ui layout/mod.rs](https://docs.rs/crate/bevy_ui/latest/source/src/layout/mod.rs), [Taffy](https://github.com/dioxuslabs/taffy), [bevy_input_focus](https://docs.rs/crate/bevy_input_focus/latest), [Bevy 0.19](https://bevy.org/news/bevy-0-19/), [Bevy 0.20](https://bevy.org/news/bevy-0-20/)
- RmlUi: [README](https://github.com/mikke89/RmlUi/blob/master/readme.md), [릴리스](https://github.com/mikke89/RmlUi/releases), [데이터 바인딩](https://mikke89.github.io/RmlUiDoc/pages/data_bindings.html), [뷰와 컨트롤러](https://mikke89.github.io/RmlUiDoc/pages/data_bindings/views_and_controllers.html), [RCSS 애니메이션·변환](https://mikke89.github.io/RmlUiDoc/pages/rcss/animations_transitions_transforms.html), [C++ 애니메이션](https://mikke89.github.io/RmlUiDoc/pages/cpp_manual/animations_transforms.html), [사용자 인터페이스 속성(nav)](https://mikke89.github.io/RmlUiDoc/pages/rcss/user_interface.html), [로컬라이즈](https://mikke89.github.io/RmlUiDoc/pages/localisation.html), [데코레이터](https://mikke89.github.io/RmlUiDoc/pages/rcss/decorators.html), [렌더 인터페이스](https://mikke89.github.io/RmlUiDoc/pages/cpp_manual/interfaces/render.html), [폰트 효과 원본](https://github.com/mikke89/RmlUiDoc/blob/master/pages/rcss/font_effects.md), [텍스트 원본](https://github.com/mikke89/RmlUiDoc/blob/master/pages/rcss/text.md), [vcpkg 포트](https://github.com/microsoft/vcpkg/blob/master/ports/rmlui/vcpkg.json)
- NoesisGUI: [C++ 시작하기](https://www.noesisengine.com/docs/Gui.Core.GettingStartedNative.html), [SDK 가이드](https://www.noesisengine.com/docs/Gui.Core.SDKGuide.html), [핫 리로드](https://noesisengine.com/docs/Gui.Core.HotReloadTutorial.html), [변경 기록](https://www.noesisengine.com/docs/Gui.Core.Changelog.html), [제품 페이지](https://www.noesisengine.com/noesisgui/)
- Coherent: [Gameface 기능](https://coherent-labs.com/all-features-gameface), [HTML 데이터 바인딩(Prysm)](https://docs.coherent-labs.com/cpp-prysm/integration/optional_features/htmldatabinding_native/)
- Dear ImGui: [README](https://github.com/ocornut/imgui)
- 서브컬처 게임: [섀도우버스 CEDEC 2017](https://gamebiz.jp/news/192687), [프린세스 커넥트 CEDEC 2018](https://gamebiz.jp/news/218678), [프로젝트 세카이 CEDEC 2024](https://www.gamer.ne.jp/news/202408220014/), [다비스타 UI 프레임워크 CEDEC 2017](https://gamebiz.jp/news/192694), [원신 콘솔 개발(Unity Dojo)](https://www.docswell.com/s/UnityJapan/KWRPQ5-210617-unity-dojo20211mihoyozhenzhongyi).
  열지 못한 자료: [학원 아이돌마스터 UI 연출 CEDEC+KYUSHU 2026](https://gamebiz.jp/news/435698)
