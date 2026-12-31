// Tests for the files script in zipscope.html. Run: node --test tools/test_zipscope_files.js
"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { BLOCK, pcDisk, hfsDisk, hfsPlusDisk } = require("./zipscope_disks.js");

const html = fs.readFileSync(path.join(__dirname, "zipscope.html"), "utf8");
const script = (id) => new RegExp(`<script id="${id}">([\\s\\S]*?)</script>`).exec(html)[1];
const Files = new Function(script("core") + script("files") + "\nreturn ZipFiles;")();
const { OWNER } = Files;

/** Opens a disk; the bad blocks are zeros in the image, as zipimage.py leaves them. */
async function open(img, bad = []) {
  const copy = Uint8Array.from(img), n = Math.ceil(img.length / BLOCK), statuses = new Uint8Array(n);
  for (const b of bad) { statuses[b] = 3; copy.fill(0, b * BLOCK, (b + 1) * BLOCK); }
  const source = { size: copy.length, read: async (pos, size) => copy.slice(pos, pos + size) };
  const disk = await Files.open(source, statuses, n);
  disk.find = (p) => {
    const e = disk.entries.find((x) => disk.path(x) === p);
    assert.ok(e, `${p} not in ${disk.entries.map((x) => disk.path(x))}`);
    return e;
  };
  disk.bytes = async (p, fork = "data") => Buffer.from(await disk.read(disk.find(p)[fork], 0, Infinity));
  return disk;
}
const paths = (disk) => disk.entries.map((e) => disk.path(e)).sort();

for (const clusters of [4200, 2000]) {
  test(`PC disk with ${clusters} clusters`, async () => {
    const pc = pcDisk({ clusters }), disk = await open(pc.img);
    assert.deepEqual(disk.volumes.map((v) => [v.kind, v.name]), [[clusters < 4085 ? "FAT12" : "FAT16", "MYDISK"]]);
    assert.deepEqual(paths(disk), ["EMPTY", "ODD.BIN", "SUB", "SUB/A long file name.txt", "readme.txt", "ÜBER.DAT"].sort());
    assert.deepEqual(await disk.bytes("readme.txt"), pc.readme);
    assert.deepEqual(await disk.bytes("SUB/A long file name.txt"), pc.deep);
    assert.deepEqual(await disk.bytes("ODD.BIN"), pc.odd);  // from odd clusters on, not in order
    assert.equal((await disk.bytes("EMPTY")).length, 0);
    assert.deepEqual(disk.find("readme.txt").data.runs, [[pc.data, 1], [pc.data + 2, 2]]);
    assert.equal(disk.find("readme.txt").date, "1999-12-31");
    assert.equal(disk.find("SUB").folder, true);
    assert.deepEqual(disk.notes, []);
    const who = (b) => disk.owners[b];
    assert.equal(who(pc.data + 2), disk.find("readme.txt").index);
    assert.equal(who(pc.data + 1), disk.find("SUB").index);
    assert.equal(who(pc.data + 7), OWNER.free);
    assert.equal(who(pc.fats[1]), OWNER.system);
    assert.equal(who(0), OWNER.system);
    assert.equal(who(5), OWNER.none);
  });
}

test("PC disk without a partition table, and with a lost one", async () => {
  assert.ok(paths(await open(pcDisk({ partition: 0 }).img)).includes("readme.txt"));
  const disk = await open(pcDisk().img, [0]);
  assert.ok(paths(disk).includes("readme.txt"));
  assert.match(disk.notes.join(), /partition table/);
});

test("what bad blocks cost on a PC disk", async () => {
  const pc = pcDisk(), disk = await open(pc.img, [pc.data + 3, pc.data + 100]);
  assert.deepEqual(disk.damage(disk.find("readme.txt")), { blocks: 1, unknown: 0 });
  assert.deepEqual(disk.damage(disk.find("SUB/A long file name.txt")), { blocks: 0, unknown: 0 });
  assert.deepEqual(disk.lost(), { files: 1, free: 1, system: 0, none: 0 });
});

test("a bad block in one FAT is replaced from the other", async () => {
  const pc = pcDisk(), disk = await open(pc.img, [pc.fats[0]]);
  assert.deepEqual(await disk.bytes("readme.txt"), pc.readme);
  const none = await open(pc.img, pc.fats);
  assert.deepEqual(none.damage(none.find("readme.txt")), { blocks: 0, unknown: 1300 - 512 });  // the first block is in the directory
  assert.match(none.notes.join(), /file allocation table/);
});

test("a bad directory is reported", async () => {
  const pc = pcDisk(), disk = await open(pc.img, [pc.data + 1]);
  assert.ok(!paths(disk).includes("SUB/A long file name.txt"));
  assert.match(disk.notes.join(), /SUB/);
});

test("loops and nonsense on a PC disk end", async () => {
  const pc = pcDisk();
  pc.link(5, 2);  // readme.txt goes round
  assert.deepEqual((await open(pc.img)).damage((await open(pc.img)).find("readme.txt")), { blocks: 0, unknown: 0 });
  pc.link(4, 0xFFF0 - 1);  // out of the disk
  const disk = await open(pc.img);
  assert.equal(disk.damage(disk.find("readme.txt")).unknown, 1300 - 1024);
  const sub = pcDisk();
  sub.img.writeUInt16LE(3, (sub.data + 1) * BLOCK + 32 * 4 + 26);
  sub.img[(sub.data + 1) * BLOCK + 32 * 4 + 11] = 16;  // SUB contains itself
  assert.ok((await open(sub.img)).entries.length < 10);
});

test("classic Mac disk", async () => {
  const mac = hfsDisk(), disk = await open(mac.img);
  assert.deepEqual(disk.volumes.map((v) => [v.kind, v.name]), [["HFS", "Old Mac"]]);
  assert.deepEqual(paths(disk), ["Café", "Café/a:b", "pieces"]);  // a slash in a name is not a folder
  assert.deepEqual(await disk.bytes("pieces"), mac.long);   // needs the extents tree
  assert.deepEqual(await disk.bytes("pieces", "resource"), mac.rsrc);
  assert.deepEqual(await disk.bytes("Café/a:b"), mac.inner);
  const e = disk.find("pieces");
  assert.deepEqual([e.type, e.creator, e.date], ["TEXT", "ttxt", "1999-12-31"]);
  assert.deepEqual(disk.notes, []);
  assert.equal(disk.owners[mac.block(41)], e.index);
  assert.equal(disk.owners[mac.block(100)], OWNER.free);
  assert.equal(disk.owners[mac.block(70)], OWNER.none);  // in use, but by no file
  assert.equal(disk.owners[mac.block(3)], OWNER.system);
});

for (const wrapped of [false, true]) {
  test(`HFS+ disk${wrapped ? " inside an HFS volume" : ""}`, async () => {
    const mac = hfsPlusDisk({ wrapped }), disk = await open(mac.img);
    assert.deepEqual(disk.volumes.map((v) => [v.kind, v.name]), [["HFS+", "New Mac"]]);
    assert.deepEqual(paths(disk), ["Café", "Café/small", "pieces"]);
    assert.deepEqual(await disk.bytes("pieces"), mac.long);
    assert.deepEqual(await disk.bytes("Café/small"), mac.small);
    assert.equal((await disk.bytes("Café/small", "resource")).toString(), "RSC");
    assert.deepEqual(disk.notes, []);
    assert.equal(disk.owners[mac.block(60)], disk.find("pieces").index);
    assert.equal(disk.owners[mac.block(100)], OWNER.free);
    assert.equal(disk.owners[mac.block(7)], OWNER.system);
  });
}

test("reading part of a file", async () => {
  const mac = hfsDisk(), disk = await open(mac.img), fork = disk.find("pieces").data;
  for (const [pos, size] of [[700, 900], [512, 512], [0, 1], [1023, 2], [3000, 1e9], [9999, 5]]) {
    assert.deepEqual(Buffer.from(await disk.read(fork, pos, size)), mac.long.subarray(pos, pos + size), `${pos}, ${size}`);
  }
});

test("pieces that can't be right are left out", async () => {
  const past = hfsDisk(), at = past.img.indexOf("a/b") + 3 + 74;
  past.img.writeUInt16BE(199, at);
  past.img.writeUInt16BE(2, at + 2);  // ends after the volume
  let disk = await open(past.img);
  assert.deepEqual(disk.damage(disk.find("Café/a:b")), { blocks: 0, unknown: 7 });
  const gap = hfsDisk();
  gap.img.writeUInt16BE(4, (gap.block(0) + 1) * 512 + 14 + 6);  // the fourth part is missing
  disk = await open(gap.img);
  assert.equal(disk.damage(disk.find("pieces")).unknown, 4 * 1024 + 100 - 3 * 1024);
});

test("a bad catalog node hides only its own files", async () => {
  const mac = hfsPlusDisk(), disk = await open(mac.img, [mac.block(8)]);  // node 2, with "pieces"
  assert.deepEqual(paths(disk), ["Café", "Café/small"]);                  // node 3 is found without the link
  assert.match(disk.notes.join(), /list of files/);
  const old = hfsDisk(), first = await open(old.img, [old.block(2) + 1]);  // node 1, with the folder
  assert.deepEqual(paths(first), ["(folder not found)", "(folder not found)/a:b", "pieces"]);
});

test("bad extents tree: the end of the file is unknown", async () => {
  const mac = hfsDisk(), disk = await open(mac.img, [mac.block(0) + 1]);
  assert.deepEqual(disk.damage(disk.find("pieces")), { blocks: 0, unknown: 4 * 1024 + 100 - 3 * 1024 });
  assert.match(disk.notes.join(), /pieces of files/);
});

test("bad header blocks", async () => {
  const mac = hfsDisk();
  assert.match((await open(mac.img, [66])).notes.join(), /can't be read|no files/i);
  assert.deepEqual(paths(await open(mac.img, [mac.block(2)])), ["Café", "Café/a:b", "pieces"]);  // catalog header
});

test("bad blocks after the end of a file cost nothing", async () => {
  const mac = hfsPlusDisk(), disk = await open(mac.img, [mac.block(50) + 1]);
  assert.deepEqual(disk.damage(disk.find("Café/small")), { blocks: 0, unknown: 0 });
});

test("other disks and noise", async () => {
  assert.match((await open(Buffer.alloc(200 * BLOCK))).notes.join(), /no files/i);
  // Random damage to valid disks: any answer is fine, but no error and no endless loop.
  let seed = 12345;
  const random = (n) => (seed = (seed * 1103515245 + 12345) % 2147483648) % n;
  for (const make of [() => pcDisk({ clusters: 2000 }), hfsDisk, hfsPlusDisk, () => hfsPlusDisk({ wrapped: true })]) {
    const good = make().img;
    for (let round = 0; round < 150; round++) {
      const img = Buffer.from(good);
      for (let i = 0; i < 30; i++) img[random(Math.min(img.length, 90 * BLOCK))] = random(256);
      const disk = await open(img);
      for (const e of disk.entries) { disk.path(e); disk.damage(e); if (!e.folder) await disk.read(e.data, 0, 5000); }
    }
  }
});

test("hostile disks cost little time and memory", async () => {
  // Thousands of files that share one long chain in pieces.
  const pc = pcDisk({ clusters: 60000 }), list = [];
  for (let c = 100; c < 59000; c += 2) list.push(c);
  list.forEach((c, i) => pc.link(c, list[i + 1] || 0xFFFF));
  const folder = [];
  for (let c = 60; c < 95; c++) { folder.push(c); pc.link(c, c < 94 ? c + 1 : 0xFFFF); }
  const v = (pc.data + 60 - 2) * BLOCK;
  for (let i = 0; i < 35 * 16; i++) {
    pc.img.write(`F${String(i).padStart(7, "0")}DAT`, v + i * 32);
    pc.img[v + i * 32 + 11] = 32;
    pc.img.writeUInt16LE(100, v + i * 32 + 26);
    pc.img.writeUInt32LE(0xFFFFFFFF, v + i * 32 + 28);
  }
  pc.img.writeUInt16LE(60, pc.root * BLOCK + 32 * 3 + 26);  // SUB
  // Blocks of 2 GB, and a volume far larger than the image.
  const plus = hfsPlusDisk().img, old = hfsDisk().img, big = hfsPlusDisk().img;
  plus.writeUInt32BE(0x80000000, 66 * BLOCK + 40);
  old.writeUInt32BE(0x7FFFFE00, 66 * BLOCK + 20);
  big.writeUInt32BE(0x400000, 66 * BLOCK + 40);
  const start = Date.now(), before = process.memoryUsage().rss;
  for (const img of [pc.img, plus, old, big]) {
    const disk = await open(img);
    for (const e of disk.entries) disk.damage(e);
    disk.lost();
    if (img === pc.img) assert.match(disk.notes.join(), /contradict/);
  }
  assert.ok(Date.now() - start < 5000, `${Date.now() - start} ms`);
  assert.ok(process.memoryUsage().rss - before < 6e8, `${(process.memoryUsage().rss - before) / 1e6} MB`);
});

test("safe names for saving", () => {
  assert.equal(Files.saveName("a/b:c\\d\u0000\n.txt"), "a-b-c-d--.txt");
  assert.equal(Files.saveName(".."), "file");
  assert.equal(Files.saveName(""), "file");
});
