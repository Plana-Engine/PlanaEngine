"use strict";

// Stands in for the launcher program: sends the page every state of STATES (TestLauncherPage.cpp), then replaces the
// document with a report of what the page drew, read and sent back.

const report = { Errors: [], Actions: [], Drawn: [], UnknownNames: [] };
const sentNames = new Set();
const readNames = new Set();
const watchers = new WeakMap();
let sendToPage = null;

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

// The browser's virtual time can run out before it draws a frame.
window.requestAnimationFrame = (draw) => setTimeout(draw, 16);
window.chrome ??= {};
window.chrome.webview = {
  addEventListener: (_type, listener) => {
    sendToPage = listener;
  },
  postMessage: (message) => report.Actions.push(message.Action),
};
window.addEventListener("error", (event) => report.Errors.push(event.message));
window.addEventListener("unhandledrejection", (event) => report.Errors.push(String(event.reason)));

function drawStates() {
  for (const state of STATES) {
    try {
      sendToPage({ data: watch(state) });
    } catch (error) {
      report.Errors.push(String(error));
    }
    const texts = {};
    for (const id of ["product-title", "product-description", "news-title", "message", "main-button"]) {
      texts[id] = document.getElementById(id).textContent;
    }
    report.Drawn.push(texts);
  }
}

window.addEventListener("load", () => {
  drawStates();
  setTimeout(() => {
    report.UnknownNames = [...readNames].filter((name) => !sentNames.has(name));
    const text = document.createElement("pre");
    text.textContent = JSON.stringify(report);
    document.body.replaceChildren(text);
  }, 1000);
});
