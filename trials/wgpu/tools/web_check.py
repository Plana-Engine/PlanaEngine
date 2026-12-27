"""Opens the web page of the trial in real browsers and writes down its numbers and pictures.

web_check.py <web folder> <out folder> <browser>...   (safari, chrome, edge)
"""
import base64, functools, http.server, json, pathlib, sys, threading, time
from selenium import webdriver

READ_CANVAS = """
const done = arguments[0];
requestAnimationFrame(() => done(document.querySelector('canvas').toDataURL('image/png')));
"""

web, out = sys.argv[1], pathlib.Path(sys.argv[2])


class Quiet(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, ".wasm": "application/wasm"}

    def log_message(self, *_):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 8123), functools.partial(Quiet, directory=web))
threading.Thread(target=server.serve_forever, daemon=True).start()


def open_browser(name):
    if name == "safari":
        return webdriver.Safari()
    options = webdriver.ChromeOptions() if name == "chrome" else webdriver.EdgeOptions()
    options.add_argument("--enable-unsafe-webgpu")
    return webdriver.Chrome(options=options) if name == "chrome" else webdriver.Edge(options=options)


for name in sys.argv[3:]:
    try:
        browser = open_browser(name)
        browser.set_script_timeout(60)
        browser.set_window_size(1280, 900)
        browser.get("http://127.0.0.1:8123/index.html")
        state = {}
        for _ in range(60):
            time.sleep(1)
            state = browser.execute_script(
                "return {wait: document.getElementById('wait').textContent, numbers: self.trialNumbers,"
                " about: document.getElementById('about').textContent, agent: navigator.userAgent}")
            if state["numbers"] and _ > 15 or "못했습니다" in state["wait"] or "없습니다" in state["wait"]:
                break
        print(name, json.dumps(state, ensure_ascii=False), flush=True)
        browser.save_screenshot(str(out / f"web-{name}.png"))
        for mode in ("mode-gpu", "mode-cpu"):
            browser.find_element("id", mode).click()
            time.sleep(12)
            print(name, mode, browser.execute_script("return JSON.stringify(self.trialNumbers)"), flush=True)
            picture = browser.execute_async_script(READ_CANVAS)
            (out / f"web-{name}-{mode}.png").write_bytes(base64.b64decode(picture.split(",")[1]))
        browser.quit()
    except Exception as problem:  # one browser must not stop the next
        print(name, "FAILED", repr(problem)[:800], flush=True)
