#!/usr/bin/env python3
"""Copies a Zip disk to an image file through the zipbridge board (firmware 0.7 or later).

    python3 zipimage.py disk.img

Reads only; nothing is written to the disk. Progress is kept in disk.img.map, a GNU ddrescue
map file, so an interrupted copy goes on where it stopped. Protocol: docs/superpowers/specs/
2026-12-28-rescue-design.md, step 2.
"""
import argparse
import glob
import hashlib
import os
import pathlib
import re
import select
import sys
import termios
import time
import tty
import zlib

BLOCK = 512
CHUNK = 64                # blocks per request
ANSWER_S = 60             # the board gives up on the drive long before this
MAP_EVERY_S = 5
MAX_BAD_CHUNKS = 10
MAX_TRIES = 3             # for a damaged transfer, and for sessions without progress


class Problem(Exception):
    """Something the user should know; no traceback."""


class SessionLost(Problem):
    """The board ended the session."""


class ReadError(Exception):
    def __init__(self, key, asc, ascq):
        super().__init__(f"sense {key:X}/{asc:02X}/{ascq:02X}")
        self.key = key


class Map:
    """Areas of the image as (position, size, status), in ddrescue's format.

    '?' not tried, '+' done, '*' failed as a chunk, '/' failed, not every block tried, '-' bad."""

    def __init__(self, size, serial):
        self.areas = [(0, size, "?")]
        self.serial = serial

    @property
    def size(self):
        return self.areas[-1][0] + self.areas[-1][1]

    def total(self, status):
        return sum(size for _, size, s in self.areas if s == status)

    def set(self, pos, size, status):
        end = pos + size
        parts = []
        for p, n, s in self.areas:
            if p < pos:
                parts.append((p, min(p + n, pos) - p, s))
            if p <= pos < p + n:
                parts.append((pos, size, status))
            if p + n > end:
                parts.append((max(p, end), p + n - max(p, end), s))
        merged = []
        for p, n, s in parts:
            if merged and merged[-1][2] == s:
                p0, n0, _ = merged.pop()
                p, n = p0, n0 + n
            merged.append((p, n, s))
        self.areas = merged  # in one step: Ctrl-C can come at any time

    def save(self, path):
        todo = [p for p, _, s in self.areas if s == "?"]
        lines = ["# Mapfile. Created by zipimage.py", f"# zip serial: {self.serial}",
                 "# current_pos  current_status  current_pass",
                 f"0x{todo[0] if todo else 0:08X}     {'?' if todo else '+'}               1",
                 "#      pos        size  status"]
        lines += [f"0x{p:08X}  0x{n:08X}  {s}" for p, n, s in self.areas]
        tmp = path.with_name(path.name + ".tmp")
        with open(tmp, "w") as f:
            f.write("\n".join(lines) + "\n")
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)

    @classmethod
    def load(cls, path):
        serial, rows = "", []
        try:
            for line in path.read_text().splitlines():
                if line.startswith("# zip serial:"):
                    serial = line.split(":", 1)[1].strip()
                elif line.strip() and not line.startswith("#"):
                    rows.append(line.split())
            areas = [(int(p, 0), int(n, 0), s) for p, n, s in rows[1:]]
        except (ValueError, UnicodeDecodeError) as e:
            raise Problem(f"{path} is not a usable map file ({e})") from None
        end = 0
        for p, n, s in areas:
            if p != end or n <= 0 or n % BLOCK or s not in ("?", "*", "/", "-", "+"):
                raise Problem(f"{path} is not a usable map file (area at 0x{p:X})")
            end = p + n
        if not areas:
            raise Problem(f"{path} is not a usable map file (no areas)")
        m = cls(end, serial)
        m.areas = areas
        return m


class Board:
    """The serial connection and the 'rescue serve' protocol."""

    def __init__(self, port):
        self.buf = b""
        self.serving = False
        try:
            self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            tty.setraw(self.fd)
        except (OSError, termios.error) as e:
            raise Problem(f"can't open {port}: {e.strerror if isinstance(e, OSError) else e}") from None
        self.blocks = 0

    def close(self):
        os.close(self.fd)

    def _fill(self, deadline):
        left = deadline - time.monotonic()
        if left <= 0:
            raise Problem("the board stopped answering")
        if select.select([self.fd], [], [], left)[0]:
            try:
                data = os.read(self.fd, 65536)
            except BlockingIOError:
                return
            except OSError:
                data = b""
            if not data:
                raise Problem("the board was unplugged")
            self.buf += data

    def _line(self, deadline):
        while b"\n" not in self.buf:
            self._fill(deadline)
        line, self.buf = self.buf.split(b"\n", 1)
        return line.strip(b"\r").decode("latin-1")

    def _bytes(self, n, deadline):
        while len(self.buf) < n:
            self._fill(deadline)
        data, self.buf = self.buf[:n], self.buf[n:]
        return data

    def _drain(self, quiet=0.2):
        """Throws away input until nothing has come for a while."""
        self.buf = b""
        while select.select([self.fd], [], [], quiet)[0]:
            try:
                if not os.read(self.fd, 65536):
                    raise Problem("the board was unplugged")
            except BlockingIOError:
                pass
            except OSError:
                raise Problem("the board was unplugged") from None

    def _send(self, text):
        try:
            os.write(self.fd, text.encode())
        except OSError:
            raise Problem("the board was unplugged") from None

    def _answer(self, deadline):
        """The next answer line. An error line means that the session is over."""
        line = self._line(deadline)
        if line.startswith(("error:", "FAULT:")) or line == "ok":
            self.serving = False
            raise SessionLost(line.removeprefix("error:").strip())
        return line

    def start(self):
        self._drain(0.5)
        self._send("\x15rescue serve\r")  # ^U clears a half-typed line
        deadline = time.monotonic() + ANSWER_S
        while True:
            line = self._answer(deadline)
            if line.startswith("RESCUE "):
                break
        words = line.split()
        if len(words) != 4 or words[1] != "1" or words[3] != str(BLOCK):
            raise Problem(f"this board speaks another protocol version ({line})")
        self.blocks = int(words[2])
        self.serving = True

    def read(self, block, count):
        for _ in range(MAX_TRIES):
            self._send(f"r {block} {count}\n")
            deadline = time.monotonic() + ANSWER_S
            line = self._answer(deadline)
            words = line.split()
            if len(words) == 4 and words[0] == "E":
                raise ReadError(*(int(w, 16) for w in words[1:]))
            if line.rsplit(" ", 1)[0] == f"D {block} {count}":
                data = self._bytes(count * BLOCK, deadline)
                if zlib.crc32(data) == int(words[3], 16):
                    return data
            self._drain()
        raise Problem("the USB connection keeps damaging data")

    def status(self):
        """The Iomega disk status page, or None."""
        self._send("s\n")
        words = self._answer(time.monotonic() + ANSWER_S).split()
        if len(words) != 2 or words[0] != "S" or words[1] == "-":
            return None
        return bytes.fromhex(words[1])

    def stop(self):
        """Ends the session; the board then restores the drive's settings."""
        if not self.serving:
            return
        self._send("\x1b")  # works while idle and while reading
        self.serving = False
        deadline = time.monotonic() + ANSWER_S
        tail = b""
        # A data answer may still be on its way, and "ok" follows it without a line
        # break, so look for the console's last words and prompt in the raw bytes.
        while True:
            if re.search(rb"(ok|error: [^\n]*\nusage: [^\n]*)\r?\n> $", tail):
                if b"could not confirm" in tail:
                    raise Problem("the drive may still have the rescue settings; turn its power off and on")
                return
            self._fill(deadline)
            tail = (tail + self.buf)[-400:]
            self.buf = b""


class Health:
    """What the disk status page says, if it looks as expected."""

    def __init__(self, page, blocks):
        self.serial, self.spares = "", None
        if page and len(page) >= 40 and page[0] == 2 and int.from_bytes(page[5:9], "big") == blocks - 1:
            self.spares = int.from_bytes(page[13:15], "big"), int.from_bytes(page[17:19], "big")
            self.serial = page[22:40].decode("latin-1").strip()
            if not self.serial.isprintable():
                self.serial = page[22:40].hex()


def find_port():
    ports = glob.glob("/dev/cu.usbmodem*")
    if len(ports) != 1:
        raise Problem("no board found; is it plugged in?" if not ports else
                      "more than one possible board; choose with --port: " + ", ".join(ports))
    return ports[0]


class Copy:
    def __init__(self, board, image, map_path, check_every):
        self.board, self.image, self.map_path = board, image, map_path
        self.check_every = check_every
        self.file = self.map = self.spares = None
        self.bad = self.since_check = self.new_bytes = 0
        self.saved_at = self.started = time.monotonic()

    def health(self):
        h = Health(self.board.status(), self.board.blocks)
        if h.spares and self.spares and min(b - a for a, b in zip(self.spares, h.spares)) < 0:
            raise Problem(f"stopping: the drive is using up the disk's spare sectors ({self.spares} -> {h.spares})")
        self.spares = self.spares or h.spares
        return h

    def open(self):
        """Opens or creates the image and map, after checking that they belong to this disk."""
        serial = self.health().serial
        size = self.board.blocks * BLOCK
        if self.map_path.exists():
            m = Map.load(self.map_path)
            if m.size != size or m.serial != serial:
                raise Problem(f"{self.map_path} belongs to a different disk")
            if not self.image.exists():
                raise Problem(f"{self.map_path} exists, but its image {self.image} doesn't")
            self.file = open(self.image, "r+b")
        elif self.image.exists():
            raise Problem(f"{self.image} already exists and has no map; choose another name")
        else:
            m = Map(size, serial)
            self.file = open(self.image, "xb")
        self.map = m
        self.save()

    def save(self):
        self.file.flush()
        os.fsync(self.file.fileno())  # the map must never claim more than the image holds
        self.map.save(self.map_path)
        self.saved_at = time.monotonic()

    def progress(self, end=""):
        done, size = self.map.total("+"), self.map.size
        rate = self.new_bytes / max(time.monotonic() - self.started, 0.001)
        left = self.map.total("?") / rate if rate else 0
        print(f"\r{done * 100 / size:5.1f}%  {done / 1e6:.1f} of {size / 1e6:.1f} MB  {rate / 1e3:.0f} KB/s  "
              f"{left / 60:.0f} min left  bad: {self.map.total('*') / 1e3:.0f} KB   ", end=end, flush=True)

    def pass_one(self):
        """Every untried chunk once."""
        while True:
            todo = next(((p, n) for p, n, s in self.map.areas if s == "?"), None)
            if not todo:
                return
            pos = todo[0]
            size = min(todo[1], CHUNK * BLOCK - pos % (CHUNK * BLOCK))
            try:
                data = self.board.read(pos // BLOCK, size // BLOCK)
            except ReadError as e:
                self.map.set(pos, size, "*")
                self.bad += 1
                print(f"\nblocks {pos // BLOCK} to {(pos + size) // BLOCK - 1} could not be read ({e})")
                if e.key == 4:
                    raise Problem("stopping: the drive reports a hardware error") from None
                if self.bad >= MAX_BAD_CHUNKS:
                    raise Problem("stopping: too many bad areas; this program can't rescue them yet") from None
            else:
                self.file.seek(pos)
                self.file.write(data)
                self.map.set(pos, size, "+")
                self.new_bytes += size
            if time.monotonic() - self.saved_at > MAP_EVERY_S:
                self.save()
            self.since_check += 1
            if self.since_check >= self.check_every:
                self.since_check = 0
                self.health()
            self.progress()

    def run(self):
        """Copies until done, starting new sessions after link errors."""
        failures = 0
        while True:
            before = self.map.total("?")
            try:
                if not self.board.serving:
                    self.board.start()
                    if Health(self.board.status(), self.board.blocks).serial != self.map.serial:
                        raise Problem("a different disk is in the drive now")
                self.pass_one()
                self.health()
                return
            except SessionLost as e:
                failures = 1 if self.map.total("?") < before else failures + 1
                print(f"\nthe board ended the session: {e}")
                if failures > MAX_TRIES:
                    raise Problem("stopping: the drive doesn't answer any more") from None


def main():
    ap = argparse.ArgumentParser(description="Copy a Zip disk to an image file. The disk is only read.")
    ap.add_argument("image", type=pathlib.Path)
    ap.add_argument("--port", help="default: the only /dev/cu.usbmodem*")
    ap.add_argument("--map", type=pathlib.Path, help="default: IMAGE.map")
    ap.add_argument("--check-every", type=int, default=512, metavar="CHUNKS",
                    help="how often to check the spare sectors (default 512 chunks = 16 MB)")
    args = ap.parse_args()
    map_path = args.map or args.image.with_name(args.image.name + ".map")

    board = copy = None
    status = 2
    try:
        board = Board(args.port or find_port())
        board.start()
        copy = Copy(board, args.image, map_path, args.check_every)
        copy.open()
        status = 1
        copy.run()
        status = 0 if copy.map.total("+") == copy.map.size else 1
    except Problem as e:
        print(f"\n{e}", file=sys.stderr)
    except KeyboardInterrupt:
        print("\ninterrupted; run the same command again to go on")
    except OSError as e:
        print(f"\n{e}", file=sys.stderr)
    if copy and copy.map:
        copy.progress("\n")
        copy.save()
        copy.file.close()
    if board:
        try:
            board.stop()
        except Problem as e:
            print(e, file=sys.stderr)
        board.close()
    if status == 0:
        with open(args.image, "rb") as f:
            print(f"complete: {args.image}\nSHA-256: {hashlib.file_digest(f, 'sha256').hexdigest()}")
    elif copy and copy.map:
        print(f"not complete; the map is {map_path}")
    return status


if __name__ == "__main__":
    sys.exit(main())
