"use strict";

// Draws the state the launcher program sends (LauncherSession.cpp ToPageJson, Main.cpp Tick) and sends back what the
// user clicks.

const host = window.chrome.webview;
const byId = (id) => document.getElementById(id);
const send = (action, details = {}) => host.postMessage({ action, ...details });

const BUSY_PHASES = ["Checking", "Downloading", "Installing", "Verifying", "Removing", "Uninstalling"];

const PHASE_NAMES = {
  Downloading: "파일을 받는 중",
  Installing: "설치하는 중",
  Verifying: "파일을 검사하는 중",
  Removing: "지우는 중",
  Uninstalling: "제거하는 중",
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
  "showcase_campfire",
  "showcase_explosion",
  "showcase_magic",
  "showcase_material",
  "showcase_smoke",
  "showcase_ui",
  "showcase_water",
  "showcase_weather",
  "template_3d",
  "third_person_sample",
];

const QUESTIONS = {
  remove: {
    title: "이 게임을 지울까요?",
    text: "언제든 다시 받을 수 있습니다. 직접 고친 파일은 지우지 않고 따로 보관합니다.",
    accept: "지우기",
  },
  repair: {
    title: "파일을 검사할까요?",
    text: "바뀌었거나 없는 파일을 처음 상태로 되돌립니다. 직접 고친 파일은 지우지 않고 따로 보관합니다.",
    accept: "검사 시작",
  },
  uninstall: {
    title: "프라나 엔진을 제거할까요?",
    text: "설치한 엔진과 샘플 게임을 지웁니다. 직접 고친 파일은 설치 폴더에 남겨 둡니다.",
    accept: "제거",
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
  return state.products.find((product) => product.name === selectedName) ?? state.products[0];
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

function drawProducts() {
  const names = state.products.map((product) => product.name).join();
  const list = byId("products");
  if (list.dataset.names !== names) {
    list.dataset.names = names;
    list.replaceChildren(
      ...state.products.map((product) => {
        const button = document.createElement("button");
        button.title = product.display_name;
        button.setAttribute("aria-label", product.display_name);
        const icon = document.createElement("img");
        icon.src = `${getPictureName(product)}_icon.webp`;
        icon.alt = "";
        button.append(icon);
        button.addEventListener("click", () => {
          selectedName = product.name;
          draw();
        });
        return button;
      }),
    );
  }
  const selected = getSelectedProduct();
  [...list.children].forEach((button, index) => {
    const product = state.products[index];
    button.setAttribute("aria-pressed", String(product === selected));
    button.classList.toggle("absent", !isInstalled(product));
  });
  setText("product-title", selected?.display_name ?? "");
  setText("product-description", selected?.description ?? "");
  showPicture(getPictureName(selected));
}

function drawNews() {
  byId("news").hidden = !state.title && !state.notes?.length;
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
  if (state.start_error) {
    return { text: `시작하지 못했습니다: ${state.start_error}`, isFailure: true };
  }
  if (state.error_code && !state.is_offline) {
    return { text: FAILURES[state.error_code] ?? `문제가 생겼습니다: ${state.error_message}`, isFailure: true };
  }
  if (state.is_offline && state.phase === "Ready") {
    return { text: "서버에 연결하지 못해 설치된 버전으로 시작합니다.", isFailure: false };
  }
  if (state.is_offline) {
    return { text: FAILURES.NotFound, isFailure: true };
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
  if (state.phase === "NotInstalled" && state.mode === "launcher") {
    return { text: "설치가 끝나지 않았습니다. 받은 곳부터 이어서 받습니다.", isFailure: false };
  }
  if (state.phase === "Ready" && state.kept_change_count > 0) {
    return { text: `직접 고친 파일 ${state.kept_change_count}개를 따로 보관했습니다.`, isFailure: false };
  }
  return { text: "", isFailure: false };
}

// What the big button says and does, or null while nothing can be pressed.
function getMainButton() {
  if (state.mode === "uninstall") {
    return state.phase === "Uninstalled"
      ? { label: "닫기", run: () => send("close") }
      : { label: "제거", run: () => send("uninstall") };
  }
  const product = getSelectedProduct();
  if (["Ready", "UpdateAvailable"].includes(state.phase) && !isInstalled(product)) {
    const hasSpace = product.disk_bytes <= state.free_bytes;
    return { label: "받기", run: hasSpace ? () => send("get", { product: product.name }) : null };
  }
  switch (state.phase) {
    case "Checking":
      return { label: "확인하는 중", run: null };
    case "NotInstalled":
      return state.mode === "install"
        ? { label: "설치", run: () => send("install") }
        : { label: "이어서 설치", run: () => send("update") };
    case "UpdateAvailable":
      return { label: "업데이트", run: () => send("update") };
    case "Downloading":
      return { label: "일시정지", run: () => send("pause") };
    case "Uninstalled":
      return { label: "닫기", run: () => send("close") };
    case "Ready":
      if (state.is_engine_running) {
        return { label: "실행 중", run: null };
      }
      return product?.is_game
        ? { label: "플레이", run: () => send("start", { product: product.name }) }
        : { label: "에디터 열기", run: () => send("edit", { product: product?.name }) };
    default:
      return null;
  }
}

function drawGraphics() {
  byId("graphics").hidden = !state.is_graphics_unsupported || state.mode === "uninstall";
  const adapter = state.graphics_adapter ? `(${state.graphics_adapter})` : "";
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

  const button = getMainButton();
  byId("main-button").hidden = button === null;
  byId("main-button").disabled = !button?.run;
  setText("main-button", button?.label ?? "");
  mainAction = button?.run ?? (() => {});
}

function drawMenu() {
  const isBusy = BUSY_PHASES.includes(state.phase);
  const product = getSelectedProduct();
  byId("edit-button").hidden = !product?.is_game || !isInstalled(product);
  byId("remove-button").hidden = !product?.is_removable;
  byId("edit-button").disabled = state.phase !== "Ready" || state.is_engine_running;
  for (const button of document.querySelectorAll('#menu [data-action="check"], #menu [data-confirm]')) {
    button.disabled = isBusy || state.is_engine_running;
  }
  byId("kept-button").hidden = state.kept_change_count === 0;
  setText("version", state.installed_version ? `버전 ${state.installed_version}` : "아직 설치되지 않음");
}

function drawUninstall() {
  const isDone = state.phase === "Uninstalled";
  setText("uninstall-title", isDone ? "제거했습니다" : "프라나 엔진 제거");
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
byId("folder-button").addEventListener("click", () => send("choose_folder"));
byId("driver-button").addEventListener("click", () => send("update_driver"));
byId("minimize-button").addEventListener("click", () => send("minimize"));
byId("close-button").addEventListener("click", () => send("close"));
byId("confirm-cancel").addEventListener("click", () => byId("confirm").close());
byId("menu-button").addEventListener("click", (event) => {
  event.stopPropagation();
  setMenuOpen(byId("menu").hidden);
});
byId("menu").addEventListener("click", (event) => {
  const { action, confirm } = event.target.dataset;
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

host.addEventListener("message", (event) => {
  const isFirst = state === null;
  state = event.data;
  draw();
  if (isFirst) {
    // The second frame starts when the first is on screen.
    requestAnimationFrame(() => requestAnimationFrame(() => send("drawn")));
  }
});
send("loaded");
