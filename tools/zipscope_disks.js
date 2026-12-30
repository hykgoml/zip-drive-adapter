// Makes small disks for the ZipScope tests: PC (FAT) and Mac (HFS, HFS+).
"use strict";
const BLOCK = 512;
const pattern = (n, seed) => Buffer.from(Array.from({ length: n }, (_, i) => (i * 7 + seed + (i >> 8)) & 255));

function pcDisk({ clusters = 4200, partition = 32, table = true } = {}) {
  const fat12 = clusters < 4085, spf = Math.ceil((clusters + 2) * (fat12 ? 1.5 : 2) / BLOCK);
  const total = 1 + 2 * spf + 2 + clusters, img = Buffer.alloc((partition + total) * BLOCK), v = partition * BLOCK;
  if (partition && table) {
    img[446 + 4] = fat12 ? 1 : 6;
    img.writeUInt32LE(partition, 446 + 8);
    img.writeUInt32LE(total, 446 + 12);
    img.writeUInt16BE(0x55AA, 510);
  }
  img.set([0xEB, 0x3C, 0x90], v);
  img.writeUInt16LE(BLOCK, v + 11);
  img[v + 13] = 1;                    // blocks per cluster
  img.writeUInt16LE(1, v + 14);       // reserved
  img[v + 16] = 2;                    // FATs
  img.writeUInt16LE(32, v + 17);      // root entries: 2 blocks
  img.writeUInt16LE(total, v + 19);
  img[v + 21] = 0xF8;
  img.writeUInt16LE(spf, v + 22);
  img.writeUInt16BE(0x55AA, v + 510);
  const fats = [partition + 1, partition + 1 + spf], root = partition + 1 + 2 * spf, data = root + 2;
  const link = (c, next) => {
    for (const f of fats) {
      if (!fat12) { img.writeUInt16LE(next & 0xFFFF, f * BLOCK + c * 2); continue; }
      const at = f * BLOCK + c + (c >> 1), old = img.readUInt16LE(at);
      img.writeUInt16LE(c & 1 ? (old & 0xF) | (next & 0xFFF) << 4 : (old & 0xF000) | (next & 0xFFF), at);
    }
  };
  link(0, 0xFFF8); link(1, 0xFFFF);
  const chain = (list, bytes) => list.forEach((c, i) => {
    link(c, i + 1 < list.length ? list[i + 1] : 0xFFFF);
    bytes.copy(img, (data + c - 2) * BLOCK, i * BLOCK, (i + 1) * BLOCK);
  });
  const entry = (name, attr, first, size, nt = 0) => {
    const e = Buffer.alloc(32);
    e.write(name, 0, "latin1"); e[11] = attr; e[12] = nt;
    e.writeUInt16LE((1999 - 1980) << 9 | 12 << 5 | 31, 24);
    e.writeUInt16LE(first, 26); e.writeUInt32LE(size, 28);
    return e;
  };
  const long = (name, short) => {
    let sum = 0;
    for (const b of Buffer.from(short, "latin1")) sum = ((sum & 1) << 7) + (sum >> 1) + b & 255;
    const parts = [];
    for (let i = 0; i * 13 < name.length; i++) {
      const e = Buffer.alloc(32, 0xFF);
      e[0] = i + 1 | ((i + 1) * 13 >= name.length ? 0x40 : 0); e[11] = 15; e[12] = 0; e[13] = sum; e.writeUInt16LE(0, 26);
      [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30].forEach((at, k) => {
        const p = i * 13 + k;
        if (p <= name.length) e.writeUInt16LE(p < name.length ? name.charCodeAt(p) : 0, at);
      });
      parts.unshift(e);
    }
    return Buffer.concat(parts);
  };
  const readme = pattern(1300, 1), deep = Buffer.from("deep file\r\n");
  chain([2, 4, 5], readme);
  chain([3], Buffer.concat([entry(".          ", 16, 3, 0), entry("..         ", 16, 0, 0),
    long("A long file name.txt", "ALONGF~1TXT"), entry("ALONGF~1TXT", 32, 6, deep.length)]));
  chain([6], deep);
  const odd = pattern(1500, 11);
  chain([11, 13, 12], odd);
  Buffer.concat([entry("MYDISK     ", 8, 0, 0), entry("README  TXT", 32, 2, readme.length, 0x18), entry("\xE5ONE    TXT", 32, 9, 5),
    entry("SUB        ", 16, 3, 0), long("Left over.txt", "OTHER   TXT"), entry("EMPTY      ", 32, 0, 0), entry("ODD     BIN", 32, 11, odd.length), entry("\x9ABER    DAT", 32, 0, 0)]).copy(img, root * BLOCK);
  return { img, fats, root, data, readme, deep, odd, link };
}

/** Nodes of a B-tree file: header, then leaves with these records. Links in the given order of leaves. */
function tree(nodeSize, leaves) {
  const out = Buffer.alloc(nodeSize * (leaves.length + 1));
  out[8] = 1;
  out.writeUInt32BE(leaves.length ? 1 : 0, 24);
  out.writeUInt16BE(nodeSize, 32);
  out.writeUInt32BE(leaves.length + 1, 36);
  leaves.forEach((records, i) => {
    const at = (i + 1) * nodeSize;
    out.writeUInt32BE(i + 1 < leaves.length ? i + 2 : 0, at);
    out[at + 8] = 0xFF; out[at + 9] = 1;
    out.writeUInt16BE(records.length, at + 10);
    let p = 14;
    records.forEach((r, k) => { out.writeUInt16BE(p, at + nodeSize - 2 * (k + 1)); r.copy(out, at + p); p += r.length; });
    out.writeUInt16BE(p, at + nodeSize - 2 * (records.length + 1));
    if (p > nodeSize - 2 * (records.length + 1)) throw new Error("node full");
  });
  return out;
}
const DAY = Date.UTC(1999, 11, 31, 23, 59, 59) / 1000 + 2082844800;
const setBits = (img, at, from, count) => { for (let b = from; b < from + count; b++) img[at + (b >> 3)] |= 0x80 >> (b & 7); };

function applePartition(img, start, blocks) {
  img.write("ER");
  [["Apple_partition_map", 1, 63], ["Apple_HFS", start, blocks]].forEach(([type, s, n], i) => {
    const at = (i + 1) * BLOCK;
    img.write("PM", at); img.writeUInt32BE(2, at + 4); img.writeUInt32BE(s, at + 8); img.writeUInt32BE(n, at + 12);
    img.write(type, at + 48);
  });
}

/** Allocation blocks of 1024 bytes from block 64+5. Extents tree in 0-1, catalog in 2-5. */
function hfsDisk() {
  const total = 200, img = Buffer.alloc((64 + 5 + total * 2 + 2) * BLOCK), m = 66 * BLOCK, first = 69;
  applePartition(img, 64, 5 + total * 2 + 2);
  const at = (ab) => (first + ab * 2) * BLOCK;
  img.write("BD", m);
  img.writeUInt16BE(3, m + 14); img.writeUInt16BE(total, m + 18); img.writeUInt32BE(1024, m + 20); img.writeUInt16BE(5, m + 28);
  img[m + 36] = 7; img.write("Old Mac", m + 37);
  img.writeUInt32BE(2048, m + 130); img.writeUInt16BE(0, m + 134); img.writeUInt16BE(2, m + 136);
  img.writeUInt32BE(4096, m + 146); img.writeUInt16BE(2, m + 150); img.writeUInt16BE(4, m + 152);
  const key = (parent, name) => {
    const k = Buffer.alloc((7 + name.length + 1) & ~1);
    k[0] = 6 + name.length; k.writeUInt32BE(parent, 2); k[6] = name.length; name.copy(k, 7);
    return k;
  };
  const folder = (parent, name, id) => {
    const d = Buffer.alloc(70); d[0] = 1; d.writeUInt32BE(id, 6); d.writeUInt32BE(DAY, 14);
    return Buffer.concat([key(parent, Buffer.from(name, "latin1")), d]);
  };
  const file = (parent, name, id, data, dataExt, rsrc = 0, rsrcExt = []) => {
    const d = Buffer.alloc(102); d[0] = 2; d.write("TEXTttxt", 4); d.writeUInt32BE(id, 20); d.writeUInt32BE(DAY, 48);
    d.writeUInt32BE(data, 26); d.writeUInt32BE(rsrc, 36);
    dataExt.flat().forEach((x, i) => d.writeUInt16BE(x, 74 + 2 * i));
    rsrcExt.flat().forEach((x, i) => d.writeUInt16BE(x, 86 + 2 * i));
    return Buffer.concat([key(parent, Buffer.from(name, "latin1")), d]);
  };
  const thread = Buffer.concat([key(2, Buffer.alloc(0)), Buffer.from([3, 0, ...Buffer.alloc(44)])]);
  const long = pattern(4 * 1024 + 100, 3), rsrc = pattern(600, 5), inner = Buffer.from("inside\r");
  tree(512, [[folder(1, "Old Mac", 2), thread, folder(2, "Caf\x8E", 16)],
    [file(2, "pieces", 17, long.length, [[10, 1], [20, 1], [30, 1]], rsrc.length, [[50, 1]])],
    [file(16, "a/b", 18, inner.length, [[60, 1]])]]).copy(img, at(2));
  const over = Buffer.alloc(20);
  over[0] = 7; over.writeUInt32BE(17, 2); over.writeUInt16BE(3, 6);
  [40, 2].forEach((x, i) => over.writeUInt16BE(x, 8 + 2 * i));
  tree(512, [[over]]).copy(img, at(0));
  [10, 20, 30, 40, 41].forEach((ab, i) => long.copy(img, at(ab), i * 1024, (i + 1) * 1024));
  rsrc.copy(img, at(50)); inner.copy(img, at(60));
  for (const [a, n] of [[0, 6], [10, 1], [20, 1], [30, 1], [40, 2], [50, 1], [60, 1], [70, 1]]) setBits(img, 67 * BLOCK, a, n);
  return { img, block: (ab) => first + ab * 2, long, rsrc, inner };
}

/** HFS+ with blocks of 1024 bytes: bitmap in 3, extents tree in 4-5, catalog in 6-9. Alone, or inside an HFS volume. */
function hfsPlusDisk({ wrapped = false } = {}) {
  const total = 200, start = wrapped ? 64 + 5 + 4 * 2 : 64, img = Buffer.alloc((start + total * 2 + 4) * BLOCK);
  applePartition(img, 64, img.length / BLOCK - 64);
  if (wrapped) {
    const w = 66 * BLOCK;
    img.write("BD", w); img.writeUInt16BE(3, w + 14); img.writeUInt16BE(204, w + 18); img.writeUInt32BE(1024, w + 20);
    img.writeUInt16BE(5, w + 28); img.write("H+", w + 124); img.writeUInt16BE(4, w + 126); img.writeUInt16BE(200, w + 128);
  }
  const h = (start + 2) * BLOCK, at = (ab) => (start + ab * 2) * BLOCK;
  const fork = (size, extents) => {
    const f = Buffer.alloc(80);
    f.writeUInt32BE(size, 4); f.writeUInt32BE(Math.ceil(size / 1024), 12);
    extents.flat().forEach((x, i) => f.writeUInt32BE(x, 16 + 4 * i));
    return f;
  };
  img.write("H+", h); img.writeUInt16BE(4, h + 2); img.writeUInt32BE(1024, h + 40); img.writeUInt32BE(total, h + 44);
  fork(1024, [[3, 1]]).copy(img, h + 112); fork(2048, [[4, 2]]).copy(img, h + 192); fork(4096, [[6, 4]]).copy(img, h + 272);
  const key = (parent, name) => {
    const k = Buffer.alloc(8 + name.length * 2);
    k.writeUInt16BE(k.length - 2, 0); k.writeUInt32BE(parent, 2); k.writeUInt16BE(name.length, 6);
    [...name].forEach((c, i) => k.writeUInt16BE(c.charCodeAt(0), 8 + 2 * i));
    return k;
  };
  const folder = (parent, name, id) => {
    const d = Buffer.alloc(88); d.writeUInt16BE(1, 0); d.writeUInt32BE(id, 8); d.writeUInt32BE(DAY, 16);
    return Buffer.concat([key(parent, name), d]);
  };
  const file = (parent, name, id, data, rsrc) => {
    const d = Buffer.alloc(88); d.writeUInt16BE(2, 0); d.writeUInt32BE(id, 8); d.writeUInt32BE(DAY, 16); d.write("TEXTttxt", 48);
    return Buffer.concat([key(parent, name), d, data, rsrc]);
  };
  const pieces = Array.from({ length: 8 }, (_, i) => [20 + 2 * i, 1]), long = pattern(9 * 1024, 9), small = Buffer.from("small file\n");
  tree(1024, [[folder(1, "New Mac", 2), folder(2, "Cafe\u0301", 16)], [file(2, "pieces", 17, fork(long.length, pieces), fork(0, []))],
    [file(16, "small", 18, fork(small.length, [[50, 1]]), fork(3, [[51, 1]]))]]).copy(img, at(6));
  const over = Buffer.alloc(12 + 64);
  over.writeUInt16BE(10, 0); over.writeUInt32BE(17, 4); over.writeUInt32BE(8, 8); over.writeUInt32BE(60, 12); over.writeUInt32BE(1, 16);
  tree(1024, [[over]]).copy(img, at(4));
  [...pieces.map(([a]) => a), 60].forEach((ab, i) => long.copy(img, at(ab), i * 1024, (i + 1) * 1024));
  small.copy(img, at(50)); img.write("RSC", at(51));
  setBits(img, at(3), 0, 10);
  for (const [a, n] of [...pieces, [50, 2], [60, 1]]) setBits(img, at(3), a, n);
  return { img, block: (ab) => start + ab * 2, long, small };
}
module.exports = { BLOCK, pcDisk, hfsDisk, hfsPlusDisk };
