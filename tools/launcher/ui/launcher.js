"use strict";

// Draws the state that the installer or the launcher sends (page.rs) and sends back what the user clicks.

const byId = (id) => document.getElementById(id);
const send = (action, details = {}) => window.ipc.postMessage(JSON.stringify({ action, ...details }));

const BUSY_PHASES = ["Checking", "Downloading", "Installing", "Verifying", "Removing", "OpeningGame", "PackagingGame", "Uninstalling"];

const PHASE_NAMES = {
  Downloading: "파일을 받는 중",
  Installing: "설치하는 중",
  Verifying: "파일을 검사하는 중",
  Removing: "지우는 중",
  OpeningGame: "게임을 여는 중",
  PackagingGame: "패키지를 만드는 중",
  Uninstalling: "삭제하는 중",
};

const FAILURES = {
  NotFound: "서버에 연결하지 못했습니다. 인터넷 연결을 확인한 뒤 다시 시도해 주세요.",
  InvalidData: "받은 파일이 손상되었습니다. 다시 시도해 주세요.",
  Unsupported: "프라나 엔진의 정식 새 버전인지 확인할 수 없어 받지 않았습니다. 잠시 뒤 다시 시도해 주세요.",
  Refused: "실행 중인 에디터와 게임을 먼저 닫아 주세요.",
  IoFailed: "파일을 쓰지 못했습니다. 디스크의 빈 공간과 폴더 권한을 확인해 주세요.",
};

// The programs with a picture (<name>.webp) and an icon (<name>_icon.webp) of their own; others show the Editor's.
const PICTURED = [
  "editor",
  "first_person_sample",
  "showcase_ai",
  "showcase_campfire",
  "showcase_destruction",
  "showcase_escape",
  "showcase_explosion",
  "showcase_interaction",
  "showcase_magic",
  "showcase_marsh",
  "showcase_material",
  "showcase_sequence",
  "showcase_smoke",
  "showcase_sound",
  "showcase_toon",
  "showcase_ui",
  "showcase_water",
  "showcase_weather",
  "template_3d",
  "third_person_sample",
];

const QUESTIONS = {
  remove: {
    title: "이 게임을 삭제할까요?",
    text: "받은 게임 파일을 지웁니다. 저장한 게임과 직접 고친 파일은 남기며, 게임은 언제든 다시 받을 수 있습니다.",
    accept: "삭제",
  },
  repair: {
    title: "파일을 검사할까요?",
    text: "바뀌었거나 없는 파일을 처음 상태로 되돌립니다. 직접 고친 파일은 지우지 않고 따로 보관합니다.",
    accept: "검사 시작",
  },
  uninstall: {
    title: "프라나 엔진을 모두 삭제할까요?",
    text: "에디터, 받은 게임, 런처와 바로 가기를 지웁니다. 직접 만들거나 고친 파일, 저장한 게임, AI 대화는 남겨 둡니다.",
    accept: "모두 삭제",
  },
};

const NEW_GAME_PICTURE = "template_3d";

const EMPTY_TABS = {
  my_games: {
    title: "내 게임",
    text: "아직 만든 게임이 없습니다. 새 게임을 만들거나, 다른 폴더에 있는 게임을 여세요.",
  },
  new_game: {
    title: "새 게임",
    text: "바닥과 하늘, 1인칭으로 걷는 캐릭터가 있는 게임에서 시작합니다. 만들면 에디터가 열립니다.",
  },
};

let state = null;
let tab = null;
let selectedName = "";
let selectedFolder = "";
let knownFolders = [];
let mainAction = () => {};

function formatBytes(bytes) {
  if (bytes >= 1e9) {
    return `${(bytes / 1e9).toFixed(2)} GB`;
  }
  return bytes >= 1e6 ? `${(bytes / 1e6).toFixed(1)} MB` : `${Math.ceil(bytes / 1e3)} KB`;
}

function setText(id, text) {
  const element = byId(id);
  if (element.textContent !== text) {
    element.textContent = text;
  }
}

function getEditor() {
  return state.products.find((product) => !product.is_game);
}

function getShowcase() {
  return state.products.filter((product) => product.is_game && product.name !== NEW_GAME_PICTURE);
}

// The product that the big button is about: the person's own games need the Editor.
function getSelectedProduct() {
  if (state.mode !== "launcher" || tab !== "showcase") {
    return getEditor();
  }
  const showcase = getShowcase();
  return showcase.find((product) => product.name === selectedName) ?? showcase[0] ?? getEditor();
}

function getSelectedGame() {
  if (state.mode !== "launcher" || tab !== "my_games") {
    return undefined;
  }
  return state.my_games.find((game) => game.folder === selectedFolder) ?? state.my_games[0];
}

function getPictureName(product) {
  return PICTURED.includes(product?.name) ? product.name : "editor";
}

function showPicture(name) {
  const art = byId("art");
  if (art.dataset.name === name) {
    return;
  }
  art.dataset.name = name;
  let picture = art.querySelector(`[data-name="${name}"]`);
  if (picture === null) {
    picture = document.createElement("img");
    picture.src = `${name}.webp`;
    picture.alt = "";
    picture.dataset.name = name;
    art.append(picture);
  }
  picture.decode().then(() => {
    for (const other of art.children) {
      other.classList.toggle("shown", other.dataset.name === art.dataset.name);
    }
  });
}

function isInstalled(product) {
  return product?.is_installed || state.phase === "NotInstalled";
}

function openTab(name) {
  tab = name;
  draw();
}

// Starts with what the person made. A game that was just made is shown as soon as it is there.
function chooseTab() {
  const folders = state.my_games.map((game) => game.folder);
  const made = folders.find((folder) => !knownFolders.includes(folder));
  if (tab === null && state.mode === "launcher") {
    tab = folders.length > 0 ? "my_games" : "showcase";
  } else if (tab === "new_game" && made) {
    tab = "my_games";
    selectedFolder = made;
    byId("new-game").reset();
  }
  knownFolders = folders;
}

function drawList(id, items, isSelected, makeButton) {
  const list = byId(id);
  const content = JSON.stringify(items.map((item) => [item.name, item.folder, item.display_name]));
  if (list.dataset.content !== content) {
    list.dataset.content = content;
    list.replaceChildren(
      ...items.map((item) => {
        const row = document.createElement("li");
        row.append(makeButton(item));
        return row;
      }),
    );
  }
  items.forEach((item, index) => {
    const button = list.children[index].firstChild;
    button.setAttribute("aria-pressed", String(isSelected(item)));
    button.classList.toggle("absent", item.is_game === true && !isInstalled(item));
  });
}

function makeProductButton(product) {
  const button = document.createElement("button");
  const icon = document.createElement("img");
  icon.src = `${getPictureName(product)}_icon.webp`;
  icon.alt = "";
  button.append(icon, product.display_name);
  button.addEventListener("click", () => {
    selectedName = product.name;
    draw();
  });
  return button;
}

function makeGameButton(game) {
  const button = document.createElement("button");
  button.textContent = game.display_name;
  button.title = game.folder;
  button.addEventListener("click", () => {
    selectedFolder = game.folder;
    draw();
  });
  return button;
}

function drawProducts() {
  document.body.dataset.tab = tab ?? "";
  for (const button of byId("tabs").children) {
    button.setAttribute("aria-pressed", String(button.dataset.tab === tab));
  }
  const product = getSelectedProduct();
  const game = getSelectedGame();
  drawList("showcase-list", getShowcase(), (item) => item.name === product?.name, makeProductButton);
  drawList("game-list", state.my_games, (item) => item.folder === game?.folder, makeGameButton);
  if (game) {
    setText("product-title", game.display_name);
    setText("product-description", game.folder);
  } else {
    setText("product-title", EMPTY_TABS[tab]?.title ?? product?.display_name ?? "");
    setText("product-description", EMPTY_TABS[tab]?.text ?? product?.description ?? "");
  }
  showPicture(tab === "new_game" ? NEW_GAME_PICTURE : getPictureName(product));
}

function drawNews() {
  byId("news").hidden = tab === "new_game" || (!state.title && !state.notes?.length);
  setText("news-title", state.title || "새 소식");
  setText("news-date", state.release_date ?? "");
  const notes = state.notes ?? [];
  const list = byId("news-notes");
  if (list.dataset.notes !== JSON.stringify(notes)) {
    list.dataset.notes = JSON.stringify(notes);
    list.replaceChildren(
      ...notes.map((note) => {
        const item = document.createElement("li");
        item.textContent = note;
        return item;
      }),
    );
  }
}

function drawFolder() {
  setText("install-folder", state.install_folder);
  setText("needed-space", state.update_disk_bytes ? formatBytes(state.update_disk_bytes) : "확인하는 중");
  setText("free-space", formatBytes(state.free_bytes));
  byId("folder-button").disabled = BUSY_PHASES.includes(state.phase);
}

function drawProgress(isWorking) {
  byId("progress").hidden = !isWorking;
  const isDownload = state.phase === "Downloading" && state.download_bytes > 0;
  const fraction = isDownload ? Math.min(1, state.downloaded_bytes / state.download_bytes) : 0;
  document.querySelector(".bar").classList.toggle("unknown", !isDownload);
  byId("progress-bar").style.width = isDownload ? `${fraction * 100}%` : "";
  setText("progress-name", PHASE_NAMES[state.phase] ?? "");
  setText("progress-percent", isDownload ? `${Math.floor(fraction * 100)}%` : "");
  setText(
    "progress-bytes",
    isDownload ? `${formatBytes(state.downloaded_bytes)} / ${formatBytes(state.download_bytes)}` : "잠시만 기다려 주세요",
  );
  setText("progress-speed", isDownload && state.bytes_per_second > 0 ? `${formatBytes(state.bytes_per_second)}/s` : "");
}

function getMessage() {
  if (state.notice) {
    return { text: state.notice, isFailure: true };
  }
  const isUnreachable = state.is_offline && state.error_code === "NotFound";
  if (state.error_code && !isUnreachable) {
    return { text: FAILURES[state.error_code] ?? `문제가 생겼습니다: ${state.error_message}`, isFailure: true };
  }
  if (state.is_offline && state.phase === "Ready" && isInstalled(getSelectedProduct())) {
    return { text: "서버에 연결하지 못해 설치된 버전으로 시작합니다.", isFailure: false };
  }
  if (state.is_offline) {
    return { text: FAILURES.NotFound, isFailure: true };
  }
  if (state.mode === "install") {
    return { text: "", isFailure: false };
  }
  const product = getSelectedProduct();
  if (["Ready", "UpdateAvailable"].includes(state.phase) && !isInstalled(product)) {
    if (product.disk_bytes > state.free_bytes) {
      return { text: `디스크에 ${formatBytes(product.disk_bytes)}가 비어 있어야 받을 수 있습니다.`, isFailure: true };
    }
    const update = state.phase === "UpdateAvailable" ? ` 새 버전 ${state.latest_version}도 함께 받습니다.` : "";
    const sizes = `받을 크기 ${formatBytes(product.download_bytes)}, 필요한 공간 ${formatBytes(product.disk_bytes)}.`;
    return { text: `${sizes}${update}`, isFailure: false };
  }
  if (state.phase === "UpdateAvailable") {
    const size = state.update_download_bytes ? ` (${formatBytes(state.update_download_bytes)})` : "";
    return { text: `새 버전 ${state.latest_version}${size}`, isFailure: false };
  }
  if (state.phase === "NotInstalled") {
    return { text: "설치가 끝나지 않았습니다. 받은 곳부터 이어서 받습니다.", isFailure: false };
  }
  if (state.phase === "Ready" && state.kept_change_count > 0) {
    return { text: `직접 고친 파일 ${state.kept_change_count}개를 따로 보관했습니다.`, isFailure: false };
  }
  return { text: "", isFailure: false };
}

function canOpenGames() {
  return ["Ready", "UpdateAvailable"].includes(state.phase) && isInstalled(getEditor()) && !state.is_engine_running;
}

function getStartButton(product) {
  if (state.is_engine_running) {
    return { label: "실행 중", run: null };
  }
  if (tab === "showcase" && product?.is_game) {
    return { label: "플레이", run: () => send("start", { product: product.name }) };
  }
  const run = (action) => (canOpenGames() ? action : null);
  if (tab === "new_game") {
    return { label: "만들 위치 고르기", run: run(() => byId("new-game").requestSubmit()) };
  }
  const game = getSelectedGame();
  return game
    ? { label: "편집", run: run(() => send("edit_game", { folder: game.folder })) }
    : { label: "새 게임 만들기", run: () => openTab("new_game") };
}

// What the big button says and does, or null while nothing can be pressed.
function getMainButton() {
  if (state.phase === "Uninstalling") {
    return null;
  }
  if (state.mode === "uninstall") {
    return state.phase === "Uninstalled"
      ? { label: "닫기", run: () => send("close") }
      : { label: "모두 삭제", run: () => send("uninstall") };
  }
  if (state.mode === "install" && !BUSY_PHASES.includes(state.phase)) {
    return { label: "설치", run: () => send("install") };
  }
  const product = getSelectedProduct();
  if (["Ready", "UpdateAvailable"].includes(state.phase) && !isInstalled(product)) {
    const hasSpace = product.disk_bytes <= state.free_bytes;
    return { label: state.is_offline ? "다시 시도" : "받기", run: hasSpace ? () => send("get", { product: product.name }) : null };
  }
  switch (state.phase) {
    case "Checking":
      // Without a network the answer takes a while, so what is here starts before it.
      return isInstalled(product) ? getStartButton(product) : { label: "확인하는 중", run: null };
    case "NotInstalled":
      return { label: "이어서 설치", run: () => send("update") };
    case "UpdateAvailable":
      return tab === "showcase" ? { label: "업데이트", run: () => send("update") } : getStartButton(product);
    case "Downloading":
      return { label: "일시정지", run: () => send("pause") };
    case "Uninstalled":
      return { label: "닫기", run: () => send("close") };
    case "Ready":
      return getStartButton(product);
    default:
      return null;
  }
}

function drawGraphics() {
  byId("graphics").hidden = state.unsupported_graphics === null || state.mode === "uninstall";
  const adapter = state.unsupported_graphics ? `(${state.unsupported_graphics})` : "";
  setText(
    "graphics-text",
    `지금 그래픽 드라이버${adapter}로는 엔진을 실행할 수 없습니다. 드라이버를 업데이트하고 런처를 다시 켜 주세요. 그래도 같으면 그래픽카드가 Vulkan 1.3을 지원하지 않는 것입니다.`,
  );
}

function drawAction() {
  const isWorking = state.phase in PHASE_NAMES;
  drawProgress(isWorking);
  const message = isWorking ? { text: "", isFailure: false } : getMessage();
  setText("message", message.text);
  byId("message").classList.toggle("failure", message.isFailure);

  byId("update-button").hidden = state.phase !== "UpdateAvailable" || tab === "showcase" || !isInstalled(getEditor());
  byId("update-button").disabled = state.is_engine_running;

  for (const id of ["play-game-button", "package-game-button"]) {
    byId(id).hidden = isWorking || !getSelectedGame();
    byId(id).disabled = !canOpenGames();
  }
  byId("choose-game-button").disabled = !canOpenGames();

  const button = getMainButton();
  byId("main-button").hidden = button === null;
  byId("main-button").disabled = !button?.run;
  setText("main-button", button?.label ?? "");
  mainAction = button?.run ?? (() => {});
}

function drawMenu() {
  const isBusy = BUSY_PHASES.includes(state.phase);
  const product = getSelectedProduct();
  setText("edit-button", product?.is_game ? "에디터로 열기" : "게임 없이 에디터 열기");
  byId("edit-button").hidden = !isInstalled(product);
  byId("edit-button").disabled = !["Checking", "Ready"].includes(state.phase) || state.is_engine_running;
  byId("remove-button").hidden = !product?.is_game || !product.is_removable;
  for (const button of document.querySelectorAll('[data-action="check"], [data-confirm]')) {
    button.disabled = isBusy || state.is_engine_running;
  }
  byId("kept-button").hidden = state.kept_change_count === 0;
  setText("version", state.installed_version ? `버전 ${state.installed_version}` : "아직 설치되지 않음");
}

function drawUninstall() {
  const isDone = state.phase === "Uninstalled";
  setText("uninstall-title", isDone ? "삭제했습니다" : "프라나 엔진 삭제");
  const kept =
    state.kept_change_count > 0 ? ` 직접 고친 파일 ${state.kept_change_count}개는 설치 폴더에 남겨 두었습니다.` : "";
  setText("uninstall-text", isDone ? `그동안 사용해 주셔서 감사합니다.${kept}` : QUESTIONS.uninstall.text);
}

function draw() {
  // Removing the engine from the menu ends on the same screen as removing it from Windows' settings.
  if (state.phase === "Uninstalling" || state.phase === "Uninstalled") {
    state.mode = "uninstall";
  }
  document.body.dataset.mode = state.mode;
  chooseTab();
  drawProducts();
  drawNews();
  drawFolder();
  drawUninstall();
  drawGraphics();
  drawAction();
  drawMenu();
}

function setMenuOpen(isOpen) {
  byId("menu").hidden = !isOpen;
  byId("menu-button").setAttribute("aria-expanded", String(isOpen));
}

function ask(action) {
  const question = QUESTIONS[action];
  setText("confirm-title", question.title);
  setText("confirm-text", question.text);
  setText("confirm-accept", question.accept);
  byId("confirm-accept").onclick = () => {
    byId("confirm").close();
    send(action, { product: getSelectedProduct()?.name });
  };
  byId("confirm").showModal();
}

byId("main-button").addEventListener("click", () => mainAction());
byId("play-game-button").addEventListener("click", () => send("play_game", { folder: getSelectedGame().folder }));
byId("package-game-button").addEventListener("click", () => send("package_game", { folder: getSelectedGame().folder }));
byId("new-game").addEventListener("submit", (event) => {
  event.preventDefault();
  if (canOpenGames()) {
    send("make_game", { name: byId("game-name").value, display_name: byId("game-title").value.trim() });
  }
});
for (const button of byId("tabs").children) {
  button.addEventListener("click", () => openTab(button.dataset.tab));
}
byId("folder-button").addEventListener("click", () => send("choose_folder"));
byId("driver-button").addEventListener("click", () => send("update_driver"));
byId("minimize-button").addEventListener("click", () => send("minimize"));
byId("close-button").addEventListener("click", () => send("close"));
byId("confirm-cancel").addEventListener("click", () => byId("confirm").close());
byId("menu-button").addEventListener("click", (event) => {
  event.stopPropagation();
  setMenuOpen(byId("menu").hidden);
});
document.addEventListener("click", (event) => {
  const { action, confirm } = event.target.closest("button")?.dataset ?? {};
  if (action) {
    send(action, { product: getSelectedProduct()?.name });
  } else if (confirm) {
    ask(confirm);
  }
});
document.addEventListener("click", () => setMenuOpen(false));
document.addEventListener("keydown", (event) => {
  if (event.key === "Escape") {
    setMenuOpen(false);
  }
});

window.receiveState = (newState) => {
  const isFirst = state === null;
  state = newState;
  draw();
  if (isFirst) {
    // The second frame starts when the first is on screen.
    requestAnimationFrame(() => requestAnimationFrame(() => send("drawn")));
  }
};
send("loaded");
