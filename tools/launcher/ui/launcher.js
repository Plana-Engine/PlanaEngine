"use strict";

// Draws the state that the installer or the launcher sends (page.rs) and sends back what the user clicks.

const byId = (id) => document.getElementById(id);
const send = (action, details = {}) => window.ipc.postMessage(JSON.stringify({ Action: action, ...details }));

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

let state = null;
let selectedName = "";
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

function getSelectedProduct() {
  return state.Products.find((product) => product.Name === selectedName) ?? state.Products[0];
}

function getPictureName(product) {
  return PICTURED.includes(product?.Name) ? product.Name : "editor";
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
  return product?.IsInstalled || state.Phase === "NotInstalled";
}

function drawProducts() {
  const names = state.Products.map((product) => product.Name).join();
  const list = byId("products");
  if (list.dataset.names !== names) {
    list.dataset.names = names;
    list.replaceChildren(
      ...state.Products.map((product) => {
        const button = document.createElement("button");
        button.title = product.DisplayName;
        button.setAttribute("aria-label", product.DisplayName);
        const icon = document.createElement("img");
        icon.src = `${getPictureName(product)}_icon.webp`;
        icon.alt = "";
        button.append(icon);
        button.addEventListener("click", () => {
          selectedName = product.Name;
          draw();
        });
        return button;
      }),
    );
  }
  const selected = getSelectedProduct();
  [...list.children].forEach((button, index) => {
    const product = state.Products[index];
    button.setAttribute("aria-pressed", String(product === selected));
    button.classList.toggle("absent", !isInstalled(product));
  });
  setText("product-title", selected?.DisplayName ?? "");
  setText("product-description", selected?.Description ?? "");
  showPicture(getPictureName(selected));
}

const GAME_BUTTONS = [
  ["edit_game", "편집"],
  ["play_game", "플레이"],
  ["package_game", "패키징"],
];

function makeGameRow(game) {
  const row = document.createElement("li");
  const name = document.createElement("span");
  name.textContent = game.DisplayName;
  name.title = game.Folder;
  row.append(name);
  for (const [action, label] of GAME_BUTTONS) {
    const button = document.createElement("button");
    button.className = "plain";
    button.textContent = label;
    button.setAttribute("aria-label", `${game.DisplayName} ${label}`);
    button.addEventListener("click", () => send(action, { Folder: game.Folder }));
    row.append(button);
  }
  return row;
}

function drawMyGames() {
  const section = byId("my-games");
  const isEditor = getSelectedProduct()?.IsGame === false;
  section.hidden = !isEditor || !["Ready", "UpdateAvailable"].includes(state.Phase);
  const list = byId("game-list");
  const games = state.MyGames.flatMap((game) => [game.Folder, game.DisplayName]).join("\n");
  if (list.dataset.games !== games) {
    list.dataset.games = games;
    list.replaceChildren(...state.MyGames.map(makeGameRow));
  }
  byId("no-games").hidden = state.MyGames.length > 0;
  for (const button of section.querySelectorAll("button")) {
    button.disabled = state.IsEngineRunning;
  }
}

function drawNews() {
  byId("news").hidden = !state.Title && !state.Notes?.length;
  setText("news-title", state.Title || "새 소식");
  setText("news-date", state.ReleaseDate ?? "");
  const notes = state.Notes ?? [];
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
  setText("install-folder", state.InstallFolder);
  setText("needed-space", state.UpdateDiskBytes ? formatBytes(state.UpdateDiskBytes) : "확인하는 중");
  setText("free-space", formatBytes(state.FreeBytes));
  byId("folder-button").disabled = BUSY_PHASES.includes(state.Phase);
}

function drawProgress(isWorking) {
  byId("progress").hidden = !isWorking;
  const isDownload = state.Phase === "Downloading" && state.DownloadBytes > 0;
  const fraction = isDownload ? Math.min(1, state.DownloadedBytes / state.DownloadBytes) : 0;
  document.querySelector(".bar").classList.toggle("unknown", !isDownload);
  byId("progress-bar").style.width = isDownload ? `${fraction * 100}%` : "";
  setText("progress-name", PHASE_NAMES[state.Phase] ?? "");
  setText("progress-percent", isDownload ? `${Math.floor(fraction * 100)}%` : "");
  setText(
    "progress-bytes",
    isDownload ? `${formatBytes(state.DownloadedBytes)} / ${formatBytes(state.DownloadBytes)}` : "잠시만 기다려 주세요",
  );
  setText("progress-speed", isDownload && state.BytesPerSecond > 0 ? `${formatBytes(state.BytesPerSecond)}/s` : "");
}

function getMessage() {
  if (state.Notice) {
    return { text: state.Notice, isFailure: true };
  }
  if (state.ErrorCode && !state.IsOffline) {
    return { text: FAILURES[state.ErrorCode] ?? `문제가 생겼습니다: ${state.ErrorMessage}`, isFailure: true };
  }
  if (state.IsOffline && state.Phase === "Ready") {
    return { text: "서버에 연결하지 못해 설치된 버전으로 시작합니다.", isFailure: false };
  }
  if (state.IsOffline) {
    return { text: FAILURES.NotFound, isFailure: true };
  }
  if (state.Mode === "install") {
    return { text: "", isFailure: false };
  }
  const product = getSelectedProduct();
  if (["Ready", "UpdateAvailable"].includes(state.Phase) && !isInstalled(product)) {
    if (product.DiskBytes > state.FreeBytes) {
      return { text: `디스크에 ${formatBytes(product.DiskBytes)}가 비어 있어야 받을 수 있습니다.`, isFailure: true };
    }
    const update = state.Phase === "UpdateAvailable" ? ` 새 버전 ${state.LatestVersion}도 함께 받습니다.` : "";
    const sizes = `받을 크기 ${formatBytes(product.DownloadBytes)}, 필요한 공간 ${formatBytes(product.DiskBytes)}.`;
    return { text: `${sizes}${update}`, isFailure: false };
  }
  if (state.Phase === "UpdateAvailable") {
    const size = state.UpdateDownloadBytes ? ` (${formatBytes(state.UpdateDownloadBytes)})` : "";
    return { text: `새 버전 ${state.LatestVersion}${size}`, isFailure: false };
  }
  if (state.Phase === "NotInstalled") {
    return { text: "설치가 끝나지 않았습니다. 받은 곳부터 이어서 받습니다.", isFailure: false };
  }
  if (state.Phase === "Ready" && state.KeptChangeCount > 0) {
    return { text: `직접 고친 파일 ${state.KeptChangeCount}개를 따로 보관했습니다.`, isFailure: false };
  }
  return { text: "", isFailure: false };
}

function getStartButton(product) {
  if (state.IsEngineRunning) {
    return { label: "실행 중", run: null };
  }
  return product?.IsGame
    ? { label: "플레이", run: () => send("start", { Product: product.Name }) }
    : { label: "에디터 열기", run: () => send("edit", { Product: product?.Name }) };
}

// What the big button says and does, or null while nothing can be pressed.
function getMainButton() {
  if (state.Phase === "Uninstalling") {
    return null;
  }
  if (state.Mode === "uninstall") {
    return state.Phase === "Uninstalled"
      ? { label: "닫기", run: () => send("close") }
      : { label: "모두 삭제", run: () => send("uninstall") };
  }
  if (state.Mode === "install" && !BUSY_PHASES.includes(state.Phase)) {
    return { label: "설치", run: () => send("install") };
  }
  const product = getSelectedProduct();
  if (["Ready", "UpdateAvailable"].includes(state.Phase) && !isInstalled(product)) {
    const hasSpace = product.DiskBytes <= state.FreeBytes;
    return { label: "받기", run: hasSpace ? () => send("get", { Product: product.Name }) : null };
  }
  switch (state.Phase) {
    case "Checking":
      // Without a network the answer takes a while, so what is here starts before it.
      return isInstalled(product) ? getStartButton(product) : { label: "확인하는 중", run: null };
    case "NotInstalled":
      return { label: "이어서 설치", run: () => send("update") };
    case "UpdateAvailable":
      return { label: "업데이트", run: () => send("update") };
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
  byId("graphics").hidden = state.UnsupportedGraphics === null || state.Mode === "uninstall";
  const adapter = state.UnsupportedGraphics ? `(${state.UnsupportedGraphics})` : "";
  setText(
    "graphics-text",
    `지금 그래픽 드라이버${adapter}로는 엔진을 실행할 수 없습니다. 드라이버를 업데이트하고 런처를 다시 켜 주세요. 그래도 같으면 그래픽카드가 Vulkan 1.3을 지원하지 않는 것입니다.`,
  );
}

function drawAction() {
  const isWorking = state.Phase in PHASE_NAMES;
  drawProgress(isWorking);
  const message = isWorking ? { text: "", isFailure: false } : getMessage();
  setText("message", message.text);
  byId("message").classList.toggle("failure", message.isFailure);

  const button = getMainButton();
  byId("main-button").hidden = button === null;
  byId("main-button").disabled = !button?.run;
  setText("main-button", button?.label ?? "");
  mainAction = button?.run ?? (() => {});
}

function drawMenu() {
  const isBusy = BUSY_PHASES.includes(state.Phase);
  const product = getSelectedProduct();
  byId("edit-button").hidden = !product?.IsGame || !isInstalled(product);
  byId("edit-button").disabled = !["Checking", "Ready"].includes(state.Phase) || state.IsEngineRunning;
  // The Editor's button removes the whole engine: the games need it no less than it needs itself.
  byId("remove-button").hidden = !product?.IsInstalled || (product.IsGame && !product.IsRemovable);
  byId("remove-button").dataset.confirm = product?.IsGame ? "remove" : "uninstall";
  for (const button of document.querySelectorAll('[data-action="check"], [data-confirm]')) {
    button.disabled = isBusy || state.IsEngineRunning;
  }
  byId("kept-button").hidden = state.KeptChangeCount === 0;
  setText("version", state.InstalledVersion ? `버전 ${state.InstalledVersion}` : "아직 설치되지 않음");
}

function drawUninstall() {
  const isDone = state.Phase === "Uninstalled";
  setText("uninstall-title", isDone ? "삭제했습니다" : "프라나 엔진 삭제");
  const kept =
    state.KeptChangeCount > 0 ? ` 직접 고친 파일 ${state.KeptChangeCount}개는 설치 폴더에 남겨 두었습니다.` : "";
  setText("uninstall-text", isDone ? `그동안 사용해 주셔서 감사합니다.${kept}` : QUESTIONS.uninstall.text);
}

function draw() {
  // Removing the engine from the menu ends on the same screen as removing it from Windows' settings.
  if (state.Phase === "Uninstalling" || state.Phase === "Uninstalled") {
    state.Mode = "uninstall";
  }
  document.body.dataset.mode = state.Mode;
  drawProducts();
  drawMyGames();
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
    send(action, { Product: getSelectedProduct()?.Name });
  };
  byId("confirm").showModal();
}

byId("main-button").addEventListener("click", () => mainAction());
byId("new-game-button").addEventListener("click", () => byId("new-game").showModal());
byId("new-game-cancel").addEventListener("click", () => byId("new-game").close());
byId("new-game").addEventListener("submit", () => {
  send("make_game", { Name: byId("game-name").value, DisplayName: byId("game-title").value.trim() });
  byId("new-game").querySelector("form").reset();
});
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
    send(action, { Product: getSelectedProduct()?.Name });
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
