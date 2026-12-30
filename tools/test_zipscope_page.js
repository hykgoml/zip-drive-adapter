// The whole ZipScope page in headless Chrome, with made-up files. Not part of ctest.
// Run: node --test tools/test_zipscope_page.js   (CHROME=path if it is not Google Chrome on a Mac)
"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { pathToFileURL } = require("node:url");

const CHROME = process.env.CHROME || "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";
const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zipscope-"));
let chrome, socket, session, lastId = 0;
const waiting = new Map(), events = [];

function send(method, params = {}) {
  return new Promise((resolve, reject) => {
    waiting.set(++lastId, { resolve, reject });
    socket.send(JSON.stringify({ id: lastId, method, params, sessionId: session }));
  });
}
async function run(expression) {
  const r = await send("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true });
  if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception.description);
  return r.result.value;
}
async function until(expression) {
  for (let i = 0; i < 100; i++) {
    if (await run(expression)) return;
    await new Promise((r) => setTimeout(r, 50));
  }
  assert.fail(`never true: ${expression}`);
}
const text = (id) => run(`document.getElementById("${id}").innerText`);
async function open(...files) {
  const { root } = await send("DOM.getDocument");
  const { nodeId } = await send("DOM.querySelector", { nodeId: root.nodeId, selector: "#files" });
  await send("DOM.setFileInputFiles", { nodeId, files });
}
const file = (name, data) => { const p = path.join(dir, name); fs.writeFileSync(p, data); return p; };
const mapText = (name) => `# Mapfile. Created by zipimage.py\n# zip serial: SECRET123\n# zip image: ${name}\n`
  + "0x00000000 ? 1\n0 25600 +\n25600 5120 *\n30720 5120 -\n35840 435200 +\n471040 40960 ?\n";

test.before(async () => {
  chrome = spawn(CHROME, ["--headless=new", "--remote-debugging-port=0", `--user-data-dir=${path.join(dir, "profile")}`,
    "--no-first-run", "--window-size=1440,1000", "about:blank"], { stdio: ["ignore", "ignore", "pipe"] });
  const url = await new Promise((resolve, reject) => {
    let out = "";
    chrome.stderr.on("data", (d) => { const m = /ws:\/\/\S+/.exec(out += d); if (m) resolve(m[0]); });
    chrome.on("error", reject);
    chrome.on("exit", () => reject(new Error("Chrome ended: " + out)));
  });
  socket = new WebSocket(url);
  await new Promise((r) => { socket.onopen = r; });
  socket.onmessage = (e) => {
    const m = JSON.parse(e.data), w = waiting.get(m.id);
    if (w) { waiting.delete(m.id); if (m.error) w.reject(new Error(m.error.message)); else w.resolve(m.result); }
    else if (m.method === "Runtime.exceptionThrown" || m.method === "Log.entryAdded") events.push(JSON.stringify(m.params));
  };
  const { targetInfos } = await send("Target.getTargets");
  const target = targetInfos.find((t) => t.type === "page").targetId;
  session = (await send("Target.attachToTarget", { targetId: target, flatten: true })).sessionId;
  for (const domain of ["Page", "Runtime", "Log", "DOM"]) await send(`${domain}.enable`);
});
test.beforeEach(async () => {
  events.length = 0;
  await send("Page.navigate", { url: pathToFileURL(path.join(__dirname, "zipscope.html")).href });
  await until(`document.readyState === "complete" && !!document.getElementById("files").onchange`);
});
test.after(async () => {
  if (socket) { session = undefined; await send("Browser.close").catch(() => {}); }
  if (chrome && chrome.exitCode === null) await new Promise((r) => chrome.on("exit", r));
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

const image = Buffer.alloc(1000 * 512);
image.write("<img src=x onerror=alert(1)> first block");
image.fill("Hello Zip! ", 512, 1024);
image.write("damaged bytes", 70 * 512);
const idle = `!document.getElementById("view").hidden && !document.getElementById("progress").textContent`;

test("image and map together", async () => {
  await open(file("a.img", image), file("a.img.map", mapText("a.img")));
  await until(idle);
  assert.equal(await text("title"), "Block 50");  // the first problem
  assert.equal(await text("hex"), "");            // not zeros
  assert.match(await text("totals"), /90\.0%\s*copied\s*10\s*bad blocks\s*10\s*failed, not narrowed down\s*80\s*not tried/);
  assert.match(await text("listbox"), /50–59.*failed[\s\S]*60–69.*bad[\s\S]*920–999.*not tried/);
  assert.equal(await run(`document.getElementById("warning").hidden && document.getElementById("error").hidden`), true);
  assert.ok(!(await run("document.documentElement.innerText")).includes("SECRET123"));
  await run(`document.getElementById("byClass").click()`);
  assert.match(await text("legend"), /empty \(897\)[\s\S]*text \(1\)[\s\S]*other data \(2\)[\s\S]*not copied \(100\)/);
  assert.deepEqual(events, []);
});

test("choosing blocks", async () => {
  await open(file("a.img", image));
  await until(idle);
  assert.match(await text("totals"), /no map/);
  assert.equal(await run(`document.getElementById("byStatus").disabled`), true);
  await until(`document.getElementById("hex").textContent.includes("<img src=x")`);  // as text
  assert.equal(await run(`document.querySelectorAll("img").length`), 0);
  await run(`document.getElementById("closeup").focus()`);
  await send("Input.dispatchKeyEvent", { type: "keyDown", key: "ArrowRight" });
  await until(`document.getElementById("title").textContent === "Block 1"`);
  await until(`document.getElementById("hex").textContent.includes("48 65 6C 6C 6F")`);
  await send("Input.dispatchKeyEvent", { type: "keyDown", key: "ArrowUp" });  // off the disk: stays
  assert.equal(await text("title"), "Block 1");
  const r = await run(`(({left, top, width, height}) => ({left, top, width, height}))(document.getElementById("map").getBoundingClientRect())`);
  const at = { x: r.left + r.width * 100.5 / 512, y: r.top + r.height * 0.75, button: "left", clickCount: 1 };
  for (const type of ["mousePressed", "mouseReleased"]) await send("Input.dispatchMouseEvent", { type, ...at });
  await until(`document.getElementById("title").textContent === "Block 612"`);
  assert.deepEqual(events, []);
});

test("damaged data is shown with a warning", async () => {
  await open(file("a.img", image), file("d.map", "# Mapfile.\n# zip damaged: 70\n0 ? 1\n0 35840 +\n35840 512 -\n36352 475648 +\n"));
  await until(idle);
  assert.equal(await text("title"), "Block 70");
  await until(`document.getElementById("hex").textContent.includes("damaged bytes")`);
  assert.match(await text("what"), /some of them are wrong/);
});

test("map for another image, then a broken one", async () => {
  const a = file("b.img", image);
  await open(a, file("b.map", mapText("other.img")));
  await until(idle);
  assert.match(await text("warning"), /other\.img/);
  await open(a, file("broken.map", "# Mapfile.\n0 ? 1\n0 512 x\n"));
  await until(`!document.getElementById("error").hidden`);
  assert.match(await text("error"), /not a usable map/);
  await open(a);
  await until(`document.getElementById("error").hidden && document.getElementById("totals").innerText.includes("no map")`);
});

test("map first, image later", async () => {
  await open(file("a.img.map", mapText("a.img")));
  await until(idle);
  assert.match(await text("warning"), /Only the map/);
  await open(file("a.img", image), file("a.img.map", mapText("a.img")));
  await until(`document.getElementById("warning").hidden`);
});

test("an image that changes while it is open", async () => {
  const p = file("c.img", image);
  await open(p);
  await until(idle);
  fs.appendFileSync(p, Buffer.alloc(512));
  await run(`document.getElementById("closeup").focus()`);
  await send("Input.dispatchKeyEvent", { type: "keyDown", key: "ArrowRight" });
  await until(`document.getElementById("error").textContent.includes("can't be read any more")`);
});

// SHOT=folder SHOT_FILES=a.img,a.img.map saves pictures of the page with real files, and the time taken.
test("pictures", { skip: !process.env.SHOT }, async () => {
  const shot = async (name) => fs.writeFileSync(path.join(process.env.SHOT, name + ".png"),
    Buffer.from((await send("Page.captureScreenshot", { captureBeyondViewport: true })).data, "base64"));
  const start = Date.now();
  await open(...process.env.SHOT_FILES.split(","));
  await until(idle);
  console.log(`analyzed in ${Date.now() - start} ms`);
  console.log("%s\n%s", await text("totals"), await text("listbox"));
  await send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: "light" }] });
  await new Promise((r) => setTimeout(r, 200));
  await shot("status");
  await run(`document.getElementById("byClass").click()`);
  console.log(await text("legend"));
  await shot("contents");
  await send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: "dark" }] });
  await new Promise((r) => setTimeout(r, 200));
  await run(`document.getElementById("byStatus").click()`);
  await shot("dark");
});
