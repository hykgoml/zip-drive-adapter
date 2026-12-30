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
const { pcDisk, hfsPlusDisk } = require("./zipscope_disks.js");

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
async function until(expression, seconds = 5) {
  for (let i = 0; i < seconds * 20; i++) {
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

const click = (selector, label) => run(`[...document.querySelectorAll(${JSON.stringify(selector)})].find((b) => b.textContent === ${JSON.stringify(label)}).click()`);
const mapWith = (size, bad) => `# Mapfile.\n0 ? 1\n0 ${bad * 512} +\n${bad * 512} 512 -\n${(bad + 1) * 512} ${size - (bad + 1) * 512} +\n`;

test("files on a PC disk, one damaged", async () => {
  const pc = pcDisk(), bad = pc.data + 3;  // the third block of readme.txt
  pc.img.fill(0, bad * 512, (bad + 1) * 512);
  await open(file("pc.img", pc.img), file("pc.map", mapWith(pc.img.length, bad)));
  await until(`${idle} && document.querySelectorAll("#filelist tr").length > 1`);
  assert.match(await text("loss"), /1 file is damaged/);
  assert.match(await text("filelist"), /SUB[\s\S]*readme\.txt\s+1,300\s+1999-12-31\s+1 block missing/);
  assert.match(await text("what"), /readme\.txt/);  // the owner of the first problem block
  await run(`document.getElementById("onlyDamaged").click()`);
  assert.equal(await run(`document.querySelectorAll("#filelist tr").length`), 2);
  await click("#filelist button", "readme.txt");
  assert.match(await text("fileinfo"), /1 block of this file was not copied/);
  assert.equal(await run(`document.getElementById("all").hidden`), false);
  await send("Browser.setDownloadBehavior", { behavior: "allow", downloadPath: dir });
  await click("#filebox button", "Save (damaged)");
  const saved = path.join(dir, "readme.txt");
  for (let i = 0; i < 100 && !fs.existsSync(saved); i++) await new Promise((r) => setTimeout(r, 50));
  const want = Buffer.from(pc.readme);
  want.fill(0, 1024);
  assert.deepEqual(fs.readFileSync(saved), want);
  await run(`document.getElementById("onlyDamaged").click()`);
  await click("#filelist button", "SUB");
  await click("#filelist button", "A long file name.txt");
  await until(`document.getElementById("preview").textContent === "deep file\\n"`);
  assert.match(await text("where"), /MYDISK/);
  await click("#where button", "MYDISK");
  assert.match(await text("filelist"), /readme\.txt/);
  assert.deepEqual(events, []);
});

test("files on a Mac disk", async () => {
  const mac = hfsPlusDisk({ wrapped: true });
  await open(file("mac.img", mac.img));
  await until(`${idle} && document.querySelectorAll("#filelist tr").length > 1`);
  assert.equal(await text("loss"), "");  // no map: nothing is known about losses
  await click("#filelist button", "Café");
  await click("#filelist button", "small");
  await until(`document.getElementById("preview").textContent === "small file\\n"`);
  assert.match(await text("fileinfo"), /TEXT/);
  assert.equal(await run(`[...document.querySelectorAll("#filebox button")].some((b) => b.textContent === "Save resource fork")`), true);
  assert.deepEqual(events, []);
});

test("a picture", async () => {
  const pc = pcDisk(), gif = Buffer.from("R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7", "base64");
  gif.copy(pc.img, pc.data * 512);
  await open(file("gif.img", pc.img));
  await until(`${idle} && document.querySelectorAll("#filelist tr").length > 1`);
  await click("#filelist button", "readme.txt");
  await until(`document.querySelector("#preview img") && document.querySelector("#preview img").naturalWidth === 1`);
  assert.deepEqual(events, []);
});

test("damage in free space only", async () => {
  const pc = pcDisk();
  await open(file("free.img", pc.img), file("free.map", mapWith(pc.img.length, pc.data + 500)));
  await until(`${idle} && document.querySelectorAll("#filelist tr").length > 1`);
  assert.match(await text("loss"), /No file is damaged.*free space/);
});

const shot = async (name) => fs.writeFileSync(path.join(process.env.SHOT, name + ".png"),
  Buffer.from((await send("Page.captureScreenshot", { captureBeyondViewport: true })).data, "base64"));

/** The page served by the app, with a simulated drive. */
async function app(t, ...faults) {
  const p = spawn("python3", [path.join(__dirname, "test_zipscope_app.py"), "serve", ...faults], { stdio: ["pipe", "pipe", "inherit"] });
  t.after(() => new Promise((r) => { p.on("exit", r); p.stdin.end(); }));
  const url = await new Promise((r) => { let out = ""; p.stdout.on("data", (d) => { if ((out += d).includes("\n")) r(out.trim()); }); });
  await send("Page.navigate", { url });
  await until(`location.protocol === "http:" && document.readyState === "complete" && !document.getElementById("drivebox").hidden`);
  await until(`!document.getElementById("check").disabled`);
}
const press = async (id) => {
  await until(`!document.getElementById("${id}").hidden && !document.getElementById("${id}").disabled`);
  await run(`document.getElementById("${id}").click()`);
};
const says = (what, seconds) => until(`${what}.test(document.getElementById("says").textContent)`, seconds);

test("opened as a file: no drive panel, no network", async () => {
  assert.equal(await run(`document.getElementById("drivebox").hidden`), true);
  assert.equal(await run(`fetch("http://127.0.0.1:9/").then(() => "sent", () => "refused")`), "refused");
  assert.ok(events.some((e) => e.includes("Content Security Policy")));
});

test("check, copy with live map, eject", async (t) => {
  await app(t, "blocks=3000", "bad=1500", "bad_count=2");
  await press("check");
  await says(/No copy of it yet/);
  assert.match(await text("says"), /1\.5 MB.*126 and 126/);
  assert.match(await run(`document.getElementById("copyname").value`), /^Zip disk \d{4}-\d\d-\d\d$/);
  await run(`document.getElementById("copyname").value = "Test one"`);
  await press("copy");
  // The map fills in while the copy runs.
  await until(`/Test one\\.img/.test(document.getElementById("name").textContent)`);
  const some = `(() => { const m = /([\\d.]+)%/.exec(document.getElementById("totals").textContent); return m && +m[1] > 0 && +m[1] < 95; })()`;
  await until(`${some} && document.getElementById("pause").disabled === false`);
  if (process.env.SHOT) await shot("copying");
  await until(`document.getElementById("pause").hidden`, 30);
  await until(`/99\\.9%/.test(document.getElementById("totals").textContent) && /2\\s*bad blocks/.test(document.getElementById("totals").textContent)`);
  await until(`/1500–1501/.test(document.getElementById("listbox").textContent)`);
  await until(`!document.getElementById("progress").textContent`);
  await run(`document.getElementById("byClass").click()`);
  assert.match(await text("legend"), /not copied \(2\)/);
  assert.doesNotMatch(await text("legend"), /not analyzed/);
  await run(`document.getElementById("goto").value = "7"; document.getElementById("goto").dispatchEvent(new KeyboardEvent("keydown", { key: "Enter" }))`);
  await until(`document.getElementById("hex").textContent.includes("31 56 7B")`);  // block 7 starts with 7 * 7
  await says(/Everything readable has been copied. Bad blocks: 2\./);
  assert.equal(await run(`document.getElementById("copy").hidden`), true);
  // Bad blocks once more: asks first.
  await press("again");
  assert.equal(await run(`document.getElementById("confirm").hidden`), false);
  await press("confirmed");
  await until(`/2\\s*of them with damaged data/.test(document.getElementById("totals").textContent)`);
  await press("eject");
  await says(/ejected/);
  await press("check");
  await says(/no disk/);
  assert.match(await text("copies"), /Test one\.img\s*99\.9%/);
  assert.deepEqual(events, []);
});

test("pause, look at another disk, continue", async (t) => {
  await app(t, "blocks=6000");
  await press("check");
  await press("copy");
  await until(`+(/([\\d.]+)%/.exec(document.getElementById("totals").textContent) || [])[1] > 0`);
  await press("pause");
  await says(/paused/);
  assert.equal(await run(`document.getElementById("copy").textContent`), "Continue the copy");
  await press("copy");
  await until(`!document.getElementById("pause").hidden`);
  await open(file("a.img", image));  // the live changes must not go into this map
  await until(`/a\\.img/.test(document.getElementById("name").textContent)`);
  await says(/copy is complete/, 30);
  assert.match(await text("totals"), /no map/);
  await run(`document.querySelector("#copies button").click()`);
  await until(`/100%/.test(document.getElementById("totals").textContent)`);
  await press("quit");
  await says(/closed/);
  events.length = 0;
});

test("name already used, and stopping at the limit", async (t) => {
  await app(t, "blocks=640", "bad=200", "bad_count=9");
  await press("check");
  await run(`document.getElementById("copyname").value = "a/b"`);
  await press("copy");
  await says(/can't be used/);
  await run(`document.getElementById("copyname").value = "b"; document.getElementById("limit").value = "2"`);
  await press("copy");
  await says(/Stopping after 2 failed reads.*Continue to go on\. Disk/);
  assert.equal(await run(`document.getElementById("again").hidden`), true);  // first the rest
  assert.ok(!(await text("says")).includes("command"));
  if (process.env.SHOT) await shot("stopped");
  events.length = 0;  // Chrome logs the refused request
});

test("warnings are always shown", async (t) => {
  await app(t, "blocks=640", "bad=200", "bad_count=2", "break=78");
  await press("check");
  await press("copy");
  await says(/Everything readable/, 20);
  await press("again");
  await press("confirmed");
  await says(/may be failing.*don't put in other disks/, 20);
  assert.doesNotMatch(await text("says"), /Everything readable/);
  assert.equal(await run(`document.getElementById("again").hidden && document.getElementById("copy").hidden`), true);
});

test("a pause that leaves the settings", async (t) => {
  await app(t, "blocks=6000", "no_restore=3");
  await press("check");
  await press("copy");
  await until(`+(/([\\d.]+)%/.exec(document.getElementById("totals").textContent) || [])[1] > 0`);
  await press("pause");
  await says(/turn its power off and on.*paused/, 20);
});

// SHOT=folder SHOT_FILES=a.img,a.img.map saves pictures of the page with real files, and the time taken.
test("pictures", { skip: !process.env.SHOT }, async () => {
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
  if (process.env.SHOT_FILE) await click("#filelist button", process.env.SHOT_FILE);
  await new Promise((r) => setTimeout(r, 300));
  await shot("contents");
  await send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: "dark" }] });
  await new Promise((r) => setTimeout(r, 200));
  await run(`document.getElementById("byStatus").click()`);
  await shot("dark");
});
