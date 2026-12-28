"use strict";

// Stands in for the program: sends the page every state of STATES (tests/all/page_in_browser.rs), then replaces the document with
// a report of what the page drew, read and sent back.

const report = { Errors: [], Actions: [], Drawn: [], UnknownNames: [] };
const sentNames = new Set();
const readNames = new Set();
const watchers = new WeakMap();
const SHOWN = ["product-title", "product-description", "news-title", "message", "main-button", "install-folder", "game-list"];

function watch(value) {
  if (typeof value !== "object" || value === null) {
    return value;
  }
  if (!watchers.has(value)) {
    const isArray = Array.isArray(value);
    if (!isArray) {
      Object.keys(value).forEach((name) => sentNames.add(name));
    }
    const get = (target, name) => {
      if (!isArray) {
        readNames.add(name);
      }
      return watch(target[name]);
    };
    watchers.set(value, new Proxy(value, { get }));
  }
  return watchers.get(value);
}

// Without a screen the browser may draw no frame at all before its time is up.
window.requestAnimationFrame = (draw) => setTimeout(draw, 16);
window.ipc = { postMessage: (message) => report.Actions.push(JSON.parse(message).Action) };
window.addEventListener("error", (event) => report.Errors.push(event.message));
window.addEventListener("unhandledrejection", (event) => report.Errors.push(String(event.reason)));

window.addEventListener("load", () => {
  for (const state of STATES) {
    try {
      window.receiveState(watch(state));
    } catch (error) {
      report.Errors.push(String(error));
    }
    report.Drawn.push(Object.fromEntries(SHOWN.map((id) => [id, document.getElementById(id).textContent])));
  }
  setTimeout(() => {
    report.UnknownNames = [...readNames].filter((name) => !sentNames.has(name));
    const text = document.createElement("pre");
    text.textContent = JSON.stringify(report);
    document.body.replaceChildren(text);
  }, 1000);
});
