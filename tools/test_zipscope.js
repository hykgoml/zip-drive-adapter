// Tests for the core script in zipscope.html. Run: node --test tools/test_zipscope.js
"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

const html = fs.readFileSync(path.join(__dirname, "zipscope.html"), "utf8");
const source = /<script id="core">([\s\S]*?)<\/script>/.exec(html)[1];
const core = new Function(source + "\nreturn ZipCore;")();
const { STATUS, CLASS } = core;

const HEAD = "# Mapfile. Created by zipimage.py\n# zip serial: SECRET123\n# zip image: a.img\n# zip spares: 126 126\n";
const map = (rows, notes = "") => HEAD + notes + "0x00000000     ?               1\n" + rows.join("\n") + "\n";
const block = (f) => Uint8Array.from({ length: 512 }, (_, i) => f(i));

test("map areas become block statuses", () => {
  const m = core.parseMap(map(["0x0 0x400 +", "0x400 0x200 *", "0x600 0x200 /", "0x800 0x200 -", "0xA00 0x600 ?"]));
  assert.equal(m.size, 0x1000);
  assert.equal(m.image, "a.img");
  assert.deepEqual([...core.blockStatuses(m, 8)],
    [STATUS.copied, STATUS.copied, STATUS.failed, STATUS.failed, STATUS.bad, STATUS.untried, STATUS.untried, STATUS.untried]);
});

test("damaged and unconfirmed blocks", () => {
  const m = core.parseMap(map(["0x0 0x200 -", "0x200 0x200 -", "0x400 0x400 ?"],
    "# zip damaged: 1\n# zip unconfirmed: 1024 512 -\n"));
  assert.deepEqual([...core.blockStatuses(m, 4)], [STATUS.bad, STATUS.damaged, STATUS.failed, STATUS.untried]);
});

test("a block with several statuses gets the worst", () => {
  const m = core.parseMap("0 ? 1\n0 100 +\n100 100 ?\n200 100 /\n300 100 -\n400 624 +\n");
  assert.deepEqual([...core.blockStatuses(m, 2)], [STATUS.bad, STATUS.copied]);
  const n = core.parseMap("0 ? 1\n0 100 ?\n100 924 +\n");
  assert.deepEqual([...core.blockStatuses(n, 2)], [STATUS.untried, STATUS.copied]);
});

test("blocks past the end of the map are not tried", () => {
  const m = core.parseMap("0 ? 1\n0 512 +\n");
  assert.deepEqual([...core.blockStatuses(m, 2)], [STATUS.copied, STATUS.untried]);
});

test("the serial number is not kept", () => {
  assert.ok(!JSON.stringify(core.parseMap(map(["0x0 0x200 +"]))).includes("SECRET123"));
});

test("Windows line ends, and a current position line without pass", () => {
  assert.equal(core.parseMap("# x\r\n0x0 ?\r\n0x0 0x200 +\r\n").areas.length, 1);
});

test("broken maps are refused", () => {
  for (const text of ["", "hello\n", "0 ? 1\n", "0 ? 1\n0 512 x\n", "0 ? 1\n0 512 +\n1024 512 +\n", "0 ? 1\n512 512 +\n",
    "0 ? 1\n0 0 +\n", "0 ? 1\n0 -512 +\n", "0 ? 1\n0 12z +\n", "0 ? 1\n0 512\n", "0 ? 1\n0 512 + 3\n",
    map(["0x0 0x200 -"], "# zip damaged: x\n"), map(["0x0 0x200 -"], "# zip unconfirmed: 0 512\n"),
    "0 ? 1\n0 0x40000000000000 +\n"]) {
    assert.throws(() => core.parseMap(text), /map/, JSON.stringify(text));
  }
});

test("map files are recognized by content", () => {
  const bytes = (s) => new TextEncoder().encode(s);
  assert.ok(core.looksLikeMap(bytes(map(["0x0 0x200 +"]))));
  assert.ok(core.looksLikeMap(bytes("# Mapfile. Created by GNU ddrescue version 1.27\n")));
  assert.ok(core.looksLikeMap(bytes("0x00000000     +               1\n")));
  assert.ok(!core.looksLikeMap(new Uint8Array(512)));
  assert.ok(!core.looksLikeMap(bytes("# Notes about my disk\n")));
  assert.ok(!core.looksLikeMap(new Uint8Array(0)));
});

test("number of blocks", () => {
  assert.equal(core.countBlocks(100663296, null), 196608);
  assert.equal(core.countBlocks(513, null), 2);
  assert.equal(core.countBlocks(512, { size: 2048 }), 4);
  assert.throws(() => core.countBlocks(0, null), /empty/);
  assert.throws(() => core.countBlocks(2 ** 30 + 1, null), /too large/);
  assert.throws(() => core.countBlocks(512, { size: 2 ** 40 }), /too large/);
});

test("warnings when map and image don't fit together", () => {
  const m = core.parseMap(map(["0x0 0x400 +", "0x400 0x400 ?"]));
  assert.deepEqual(core.mismatches(m, "a.img", 1024), []);  // shorter image, but all copied blocks are there
  assert.deepEqual(core.mismatches(m, "a.img", 2048), []);
  assert.match(core.mismatches(m, "b.img", 2048).join(), /a\.img/);
  assert.match(core.mismatches(m, "a.img", 1023).join(), /shorter/);
  assert.match(core.mismatches(m, "a.img", 4096).join(), /smaller/);
  assert.deepEqual(core.mismatches(core.parseMap("0 ? 1\n0 512 +\n"), "any.img", 512), []);  // plain ddrescue map: no name
});

test("contents of a block", () => {
  assert.equal(core.classify(block(() => 0)), CLASS.empty);
  assert.equal(core.classify(block(() => 0xF6)), CLASS.empty);
  assert.equal(core.classify(block((i) => (i === 511 ? 1 : 0))), CLASS.other);
  assert.equal(core.classify(block((i) => "Hello, Zip!\r\n\t".charCodeAt(i % 14))), CLASS.text);
  assert.equal(core.classify(block((i) => (i < 460 ? 65 + i % 20 : 0))), CLASS.other);  // 89.8% printable
  assert.equal(core.classify(block((i) => (i < 461 ? 65 + i % 20 : 0))), CLASS.text);   // 90.04%
  assert.equal(core.classify(block((i) => i & 255)), CLASS.dense);                      // 8 bits
  assert.equal(core.classify(block((i) => 128 + i % 128)), CLASS.dense);                // exactly 7 bits
  assert.equal(core.classify(block((i) => 128 + i % 100)), CLASS.other);
  assert.equal(core.classify(new Uint8Array(100)), CLASS.empty);                        // cut short
});

test("blocks that were not copied are never empty", () => {
  const statuses = Uint8Array.of(STATUS.copied, STATUS.untried, STATUS.failed, STATUS.bad, STATUS.damaged);
  const classes = new Uint8Array(5);
  core.classifyInto(classes, statuses, 0, new Uint8Array(5 * 512));
  assert.deepEqual([...classes], [CLASS.empty, CLASS.missing, CLASS.missing, CLASS.missing, CLASS.missing]);
  const alone = new Uint8Array(3);
  core.classifyInto(alone, null, 1, new Uint8Array(1024));  // no map; starts at block 1
  assert.deepEqual([...alone], [CLASS.unknown, CLASS.empty, CLASS.empty]);
});

test("a short image without a map", () => {
  const classes = new Uint8Array(4);
  core.classifyInto(classes, null, 0, new Uint8Array(700));
  assert.deepEqual([...classes], [CLASS.empty, CLASS.empty, CLASS.unknown, CLASS.unknown]);
});

test("problem list", () => {
  const S = STATUS;
  const list = core.problems(Uint8Array.of(S.copied, S.failed, S.failed, S.bad, S.damaged, S.copied, S.untried));
  assert.deepEqual(list, [
    { first: 1, last: 2, status: S.failed }, { first: 3, last: 3, status: S.bad },
    { first: 4, last: 4, status: S.damaged }, { first: 6, last: 6, status: S.untried }]);
  assert.deepEqual(core.problems(Uint8Array.of(S.copied, S.copied)), []);
});

test("counts", () => {
  const n = core.counts(Uint8Array.of(0, 1, 1, 4), 5);
  assert.deepEqual(n, [1, 2, 0, 0, 1]);
});

test("percent copied never rounds up to 100", () => {
  assert.equal(core.percent(196607, 196608), "99.9%");
  assert.equal(core.percent(196608, 196608), "100%");
  assert.equal(core.percent(1, 196608), "0.1%");  // and never down to 0
  assert.equal(core.percent(0, 196608), "0%");
  assert.equal(core.percent(1, 2), "50.0%");
});

test("hex lines", () => {
  const lines = core.hexLines(block((i) => i & 255));
  assert.equal(lines.length, 32);
  assert.equal(lines[4].offset, "040");
  assert.equal(lines[4].hex, "40 41 42 43 44 45 46 47  48 49 4A 4B 4C 4D 4E 4F");
  assert.equal(lines[4].text, "@ABCDEFGHIJKLMNO");
  assert.equal(lines[0].text, "................");
  assert.equal(lines[7].text, "pqrstuvwxyz{|}~.");
  assert.equal(core.hexLines(new Uint8Array(20)).length, 2);
});

test("close-up window stays on the disk and in whole rows", () => {
  assert.equal(core.windowStart(0, 196608), 0);
  assert.equal(core.windowStart(1000, 196608) % 32, 0);
  for (const b of [0, 31, 500, 69504, 196607]) {
    const s = core.windowStart(b, 196608);
    assert.ok(s <= b && b < s + 512 && s >= 0 && s + 512 <= 196608, String(b));
  }
  assert.equal(core.windowStart(5, 10), 0);
  const s = core.windowStart(1000, 1001);
  assert.ok(s % 32 === 0 && s <= 1000 && 1000 < s + 512);
});

test("sizes", () => {
  assert.equal(core.size(1), "512 bytes");
  assert.equal(core.size(64), "33 KB");
  assert.equal(core.size(196608), "100.7 MB");
});
