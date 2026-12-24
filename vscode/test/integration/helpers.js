"use strict";

const { chromium } = require("playwright-core");
const vscode = require("vscode");

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function until(what, condition, timeout = process.env.CI ? 60000 : 20000) {
  const end = Date.now() + timeout;
  for (;;) {
    const value = await condition();
    if (value) return value;
    if (Date.now() > end) throw new Error(`Timed out waiting for ${what}`);
    await sleep(50);
  }
}

/** Runs a command that opens a view, and returns that view. */
async function opened(command, ...args) {
  const { views } = await vscode.extensions.getExtension("keplertech.naja-schematic").activate();
  const before = views.size;
  await vscode.commands.executeCommand(command, ...args);
  if (views.size === before) throw new Error(`${command} opened no view`);
  return [...views].at(-1);
}

/** Records the messages a view's page sends from now on. */
function record(view) {
  const messages = [];
  const receive = view.receive.bind(view);
  view.receive = (message) => { messages.push(message); receive(message); };
  return {
    request: (name) => messages.filter((m) => m.type === "request")
      .map((m) => JSON.parse(m.json)).findLast((r) => r.request === name),
    errors: () => messages.filter((m) => m.type === "error").map((m) => m.text),
  };
}

/**
 * What the page draws, as the SVG it exports. Asked for until it answers: a
 * message sent while a reload replaces the page can reach neither page.
 */
async function drawing(view, page) {
  let asked = 0;
  return (await until("the drawing", () => {
    if (Date.now() - asked > 1000) {
      asked = Date.now();
      view.panel.webview.postMessage(
        { type: "reply", run: view.run, json: '{"response":"export_svg"}' });
    }
    return page.request("svg_exported");
  })).svg;
}

/** The viewer's canvas, clicked at its own coordinates: `click(x, y, button)`. */
async function canvas() {
  const window = await workbench();
  const element = await until("the viewer's canvas", async () => {
    for (const frame of window.frames()) {
      const found = await frame.$("#canvas").catch(() => null);
      if (found) return found;
    }
  });
  const box = await element.boundingBox();
  return {
    // The viewer sees input once per frame: leave it some between events.
    async click(x, y, button = "left") {
      await window.mouse.move(box.x + x, box.y + y);
      await sleep(200);
      await window.mouse.down({ button });
      await sleep(200);
      await window.mouse.up({ button });
      await sleep(200);
    },
  };
}

let browser;
/** VSCode's window, as a Playwright page. */
async function workbench() {
  browser ??= await chromium.connectOverCDP(
    `http://127.0.0.1:${process.env.NAJA_SCHEMATIC_TEST_PORT}`);
  return browser.contexts().flatMap((c) => c.pages()).find((p) => p.url().includes("workbench"));
}

module.exports = { canvas, drawing, opened, record, sleep, until, workbench };
