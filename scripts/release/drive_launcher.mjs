// Temporary check: clicks through the real installer and launcher on Windows and fails when anything is not as expected.
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
const { chromium } = createRequire(path.join(process.env.TOOLS, "x.js"))("playwright-core");
const [first, second, server, pictures] = ["first", "second", "server", "pictures"].map((n) => path.join(process.env.DRIVE, n));
fs.mkdirSync(pictures, { recursive: true });
const root = path.join(process.env.LOCALAPPDATA, "Programs", "PlanaEngine");
const releases = path.join(server, "Plana-Engine/PlanaEngine/releases");
const scene = "engine/content/scenes/default_sandbox.scene.json";
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
const done = [];
const note = (t) => { done.push(t); console.log("ok", t); };
const must = (ok, t) => { if (!ok) throw new Error(t); note(t); };
const until = async (t, seconds, f) => {
  let last;
  for (const end = Date.now() + seconds * 1000; Date.now() < end; await wait(400)) {
    try { last = await f(); if (last) return last; } catch (e) { last = e.message; }
  }
  throw new Error(`timeout: ${t} (last: ${last})`);
};
const publish = (folder, signature = `${folder}.sig`) => {
  const manifest = path.join(folder, "manifest.json");
  const tag = `v${JSON.parse(fs.readFileSync(manifest, "utf8")).version}`;
  fs.mkdirSync(path.join(releases, "latest/download"), { recursive: true });
  fs.copyFileSync(manifest, path.join(releases, "latest/download/manifest.json"));
  fs.copyFileSync(signature, path.join(releases, "latest/download/manifest.json.sig"));
  fs.cpSync(folder, path.join(releases, "download", tag), { recursive: true });
};
const running = (name) => execFileSync("tasklist", ["/fo", "csv", "/nh", "/fi", `IMAGENAME eq ${name}`], { encoding: "utf8" }).includes(name);
const kill = (name) => { try { execFileSync("taskkill", ["/f", "/im", name]); } catch {} };
const hash = (f) => createHash("sha256").update(fs.readFileSync(f)).digest("hex");
const registered = () => { try { execFileSync("reg", ["query", "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PlanaEngine"], { stdio: "ignore" }); return true; } catch { return false; } };
const shortcuts = () => [path.join(process.env.USERPROFILE, "Desktop"), path.join(process.env.APPDATA, "Microsoft/Windows/Start Menu/Programs")]
  .flatMap((f) => fs.readdirSync(f).filter((n) => n.includes("프라나")));
const port = 9222;
const env = { ...process.env, WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: `--remote-debugging-port=${port}` };
const start = (program, ...args) => spawn(program, args, { env, detached: true, stdio: "ignore" }).unref();
let page;
const connect = async () => {
  page = await until("the window's page answers", 60, async () => {
    const browser = await chromium.connectOverCDP(`http://127.0.0.1:${port}`);
    const found = browser.contexts().flatMap((c) => c.pages()).find((p) => p.url().startsWith("https://launcher.plana/"));
    if (found && (await found.evaluate(() => document.body.dataset.mode))) return found;
    const all = browser.contexts().flatMap((c) => c.pages());
    const facts = [];
    for (const p of all) facts.push([p.url(), await p.evaluate(() => [document.readyState, document.title, document.body?.outerHTML.slice(0, 200), typeof state, typeof chrome.webview, String(typeof state !== "undefined" && JSON.stringify(state)).slice(0, 300)]).catch((e) => e.message)]);
    await browser.close();
    throw new Error(`${all.length} pages ${JSON.stringify(facts)}`);
  });
};
const see = () => page.evaluate(() => ({
  mode: document.body.dataset.mode, main: document.getElementById("main-button").textContent,
  message: document.getElementById("message").textContent, version: document.getElementById("version").textContent,
  title: document.getElementById("product-title").textContent, needed: document.getElementById("needed-space").textContent,
}));
const waitMain = (label, seconds) => until(`main button '${label}'`, seconds, async () => {
  const s = await see(); if (s.main === label) return s; throw new Error(JSON.stringify(s));
});
const shoot = async (name) => {
  await wait(900);
  const file = path.join(pictures, `${name}.png`);
  try { execFileSync("pwsh", ["-NoProfile", "-Command", `Add-Type -AssemblyName System.Drawing, System.Windows.Forms; $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds; $i = New-Object System.Drawing.Bitmap $b.Width, $b.Height; [System.Drawing.Graphics]::FromImage($i).CopyFromScreen(0, 0, 0, 0, $i.Size); $i.Save('${file}')`]); } catch {}
};
const manifestVersion = (f) => JSON.parse(fs.readFileSync(path.join(f, "manifest.json"), "utf8")).version;
const installedVersion = () => JSON.parse(fs.readFileSync(path.join(root, "installed.json"), "utf8")).version;

async function run() {
  must(!fs.existsSync(root), "nothing installed at the start");
  const refusal = "정식 새 버전인지 확인할 수 없어";
  const modules = (name) => JSON.parse(execFileSync("pwsh", ["-NoProfile", "-Command", `ConvertTo-Json @((Get-Process ${name}).Modules.FileName)`], { encoding: "utf8" })).filter(Boolean);
  // A release signed for another manifest: nothing may be offered.
  publish(first, `${second}.sig`);
  start(path.join(first, "PlanaEngineSetup.exe"));
  await connect();
  await until("the wrong signature is refused", 30, async () => (await see()).message.includes(refusal));
  must(await page.evaluate(() => state.latest_version === ""), "a release with a wrong signature is refused");
  must(await page.evaluate(() => { const g = document.getElementById("graphics"); return g.checkVisibility() && g.textContent.includes("드라이버"); }), "the missing graphics driver is reported");
  await shoot("0_refused");
  const system = path.join(process.env.WINDIR, "System32").toLowerCase();
  const names = [...new Set(modules("PlanaEngineSetup").filter((m) => m.toLowerCase().startsWith(system + path.sep)).map((m) => path.basename(m)))];
  await page.click("#close-button");
  await until("closed", 20, () => !running("PlanaEngineSetup.exe"));
  // The downloads folder of a victim: a file for every DLL the installer loads.
  const plant = (program, folder) => {
    fs.mkdirSync(folder, { recursive: true });
    fs.copyFileSync(program, path.join(folder, "PlanaEngineSetup.exe"));
    for (const name of names) fs.copyFileSync(path.join(process.env.WINDIR, "System32", "version.dll"), path.join(folder, name));
    return path.join(folder, "PlanaEngineSetup.exe");
  };
  publish(first);
  const trap = path.join(process.env.DRIVE, "trap");
  start(plant(path.join(first, "PlanaEngineSetup.exe"), trap));
  await connect(); await waitMain("설치", 60);
  const taken = modules("PlanaEngineSetup").filter((m) => m.toLowerCase().startsWith(trap.toLowerCase()) && !m.toLowerCase().endsWith(".exe"));
  // Who asks for them: every module that names one of the taken files.
  if (taken.length) for (const m of modules("PlanaEngineSetup")) { try { const b = fs.readFileSync(m).toString("latin1").toLowerCase(); const w = b.replaceAll("\0", ""); for (const t of taken) { const n = path.basename(t).toLowerCase(); if (m !== t && (b.includes(n) || w.includes(n))) note(`${path.basename(m)} names ${n}`); } } catch {} }
  must(taken.length === 0, `none of ${names.length} planted DLLs is loaded: ${taken}`);
  await page.click("#close-button");
  await until("closed", 20, () => !running("PlanaEngineSetup.exe"));
  const oldTrap = path.join(process.env.DRIVE, "old_trap");
  start(plant(process.env.OLD_EXE, oldTrap)); await wait(6000);
  let old; try { old = modules("PlanaEngineSetup").filter((m) => m.toLowerCase().startsWith(oldTrap.toLowerCase()) && !m.toLowerCase().endsWith(".exe")).map((m) => path.basename(m)).join(" ") || "none"; } catch { old = "does not even start"; }
  note(`the installer before this change, same folder: ${old}`);
  kill("PlanaEngineSetup.exe"); await wait(2000);
  start(path.join(first, "PlanaEngineSetup.exe"));
  await connect();
  let s = await waitMain("설치", 60);
  must(s.mode === "install", "the installer shows the install screen");
  await until("needed space", 20, async () => (await see()).needed.endsWith("B"));
  must(await page.evaluate(async () => { await document.fonts.ready; return document.fonts.check("700 20px Pretendard") && [...document.fonts].some((f) => f.status === "loaded"); }), "Pretendard is loaded");
  await shoot("1_install");
  await page.click("#main-button");
  await until("launcher screen", 20, async () => (await see()).mode === "launcher");
  await shoot("2_download");
  await waitMain("에디터 열기", 400);
  must(installedVersion() === manifestVersion(first), `version ${manifestVersion(first)} is installed`);
  must(fs.existsSync(path.join(root, "PlanaLauncher.exe")) && registered(), "the launcher is installed and registered");
  must(shortcuts().length === 2, `shortcuts: ${shortcuts()}`);
  const buttons = await page.locator("#products button").count();
  must(buttons === 5, "five products are listed");
  for (let i = 0; i < buttons; i++) {
    await page.locator("#products button").nth(i).click();
    await until("picture", 10, () => page.evaluate(() => document.querySelector("#art .shown")?.dataset.name === document.getElementById("art").dataset.name && document.querySelector("#art .shown").naturalWidth === 1920));
    await shoot(`3_product_${i}`);
  }
  const staysOpen = (name, args, t) => {
    if (running(name)) return note(`${t} and it stays open`);
    // The runner has no graphics driver: the program itself must say so.
    const r = spawnSync(path.join(root, "engine", name), args, { encoding: "utf8", timeout: 30000 });
    const errors = `${r.stdout}${r.stderr}`.split("\n").filter((l) => /ERROR|WARN|Vulkan/i.test(l)).join(" / ").slice(0, 900);
    must(/vulkan/i.test(errors), `${t}; it stops on this PC without Vulkan (exit ${r.status}: ${errors})`);
  };
  const games = ["plana_first_person_sample.exe"];
  await page.locator("#products button").nth(1).click();
  await waitMain("플레이", 5);
  await page.click("#main-button");
  await until("the game runs", 20, () => running(games[0]));
  await wait(6000); staysOpen(games[0], ["--window"], "플레이 starts the game");
  kill(games[0]); await waitMain("플레이", 20);
  await page.locator("#products button").nth(0).click();
  await page.click("#main-button");
  await until("the Editor runs", 20, () => running("plana.exe")); await wait(8000);
  staysOpen("plana.exe", ["--editor"], "에디터 열기 starts the Editor");
  kill("plana.exe"); await waitMain("에디터 열기", 20);
  await page.click("#close-button");
  await until("closed", 20, () => !running("PlanaLauncher.exe") && !running("PlanaEngineSetup.exe"));
  note("the close button ends the program");

  fs.appendFileSync(path.join(root, scene), "  my change");
  publish(second);
  start(path.join(first, "PlanaEngineSetup.exe"));
  await connect();
  s = await waitMain("업데이트", 60);
  must(running("PlanaLauncher.exe"), "running the installer again opens the launcher");
  note(`update offered: ${s.message}`); await shoot("4_update");
  await page.click("#main-button");
  await until("the update is installed", 200, () => installedVersion() === manifestVersion(second));
  await until("the launcher replaced itself", 60, () => hash(path.join(root, "PlanaLauncher.exe")) === hash(path.join(second, "PlanaEngineSetup.exe")));
  await wait(5000); await connect();
  s = await waitMain("에디터 열기", 60);
  must(s.version.includes(manifestVersion(second)), `the new launcher shows ${s.version}`);
  const kept = fs.readdirSync(path.join(root, "kept_changes"), { recursive: true }).map(String).filter((f) => f.endsWith(".json"));
  must(kept.length === 1 && fs.readFileSync(path.join(root, "kept_changes", kept[0]), "utf8").endsWith("  my change"), "the user's change was kept");
  must(!fs.readFileSync(path.join(root, scene), "utf8").endsWith("my change"), "the new file is in place");
  await shoot("5_updated");

  // Whoever controls the releases offers an old one again, with its true signature.
  publish(first);
  const launcherHash = hash(path.join(root, "PlanaLauncher.exe"));
  await page.click("#close-button");
  await until("closed", 20, () => !running("PlanaLauncher.exe"));
  start(path.join(root, "PlanaLauncher.exe"));
  await connect();
  await until("the old release is refused", 30, async () => (await see()).message.includes(refusal));
  must(installedVersion() === manifestVersion(second) && hash(path.join(root, "PlanaLauncher.exe")) === launcherHash, "an old signed release is refused");
  await shoot("5_old_refused");
  publish(second);

  fs.rmSync(path.join(root, scene));
  await page.click("#menu-button"); await shoot("6_menu");
  await page.click('[data-confirm="repair"]'); await shoot("7_question");
  await page.click("#confirm-accept");
  await until("repair", 200, () => fs.existsSync(path.join(root, scene)));
  await waitMain("에디터 열기", 200); note("repair brings a deleted file back");
  await page.click("#close-button");
  await until("closed", 20, () => !running("PlanaLauncher.exe"));

  start(path.join(root, "PlanaLauncher.exe"), "--uninstall");
  await connect();
  s = await waitMain("제거", 60);
  must(s.mode === "uninstall", "--uninstall shows the remove screen"); await shoot("8_uninstall");
  await page.click("#main-button");
  await waitMain("닫기", 200); await shoot("9_uninstalled");
  must(!registered() && shortcuts().length === 0, "the registration and the shortcuts are gone");
  await page.click("#main-button");
  await until("closed", 20, () => !running("PlanaLauncher.exe"));
  await wait(9000);
  const left = fs.existsSync(root) ? fs.readdirSync(root) : [];
  must(left.join() === "kept_changes", `only the user's changed file is left: ${left}`);
}
let code = 0;
try { await run(); } catch (error) {
  code = 1;
  const processes = execFileSync("tasklist", ["/fo", "csv", "/nh"], { encoding: "utf8" }).split("\n").filter((l) => /plana|webview/i.test(l)).map((l) => l.split(",")[0]).join(" ");
  console.log(`::error::${error.message.replaceAll("\n", " ").slice(0, 900)} | processes: ${processes}`);
  const ask = (c) => { try { return execFileSync("pwsh", ["-NoProfile", "-Command", c], { encoding: "utf8" }).replaceAll(/\s+/g, " ").slice(0, 1800); } catch (e) { return e.message.slice(0, 300); } };
  console.log(`::notice::browser: ${ask("Get-CimInstance Win32_Process -Filter \"Name='msedgewebview2.exe'\" | Where-Object CommandLine -notmatch '--type=' | ForEach-Object CommandLine")}`);
  console.log(`::notice::windows: ${ask("Get-Process | Where-Object MainWindowHandle -ne 0 | ForEach-Object { $_.Name + '=' + $_.MainWindowTitle }")} ports: ${ask("Get-NetTCPConnection -State Listen | Where-Object LocalPort -in 9222,8123 | ForEach-Object { [string]$_.LocalAddress + ':' + $_.LocalPort }")}`);
  try { await shoot("failure"); } catch {}
}
console.log(`::notice::${done.length} checks: ${done.join("; ").replaceAll("\r", "").replaceAll("\n", " ")}`);
process.exit(code);
