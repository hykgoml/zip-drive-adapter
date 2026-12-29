#!/usr/bin/env python3
"""Copies a Zip disk to an image file through the zipbridge board (firmware 0.7 or later).

    python3 zipimage.py disk.img

Reads only; nothing is written to the disk. Progress is kept in disk.img.map, a GNU ddrescue
map file, so an interrupted copy goes on where it stopped. Protocol: docs/superpowers/specs/
2026-12-28-rescue-design.md, step 2.
"""
import argparse
import fcntl
import glob
import hashlib
import os
import pathlib
import re
import select
import subprocess
import sys
import termios
import time
import tty
import zlib

BLOCK = 512
CHUNK = 64                # blocks per request
ANSWER_S = 60             # the board gives up on the drive long before this
IDLE_S = 3                # once an answer has begun, it comes without long gaps
STOP_S = 30
MAP_EVERY_S = 5
MAX_BAD_CHUNKS = 10
MAX_TRIES = 3             # for a damaged transfer
MAX_FAILURES = 2          # sessions in a row that end without progress
POWER_ADVICE = "the drive may still have the rescue settings; turn its power off and on"


class Problem(Exception):
    """Something the user should know; no traceback."""


class SessionLost(Problem):
    """The board ended the session."""


class ReadError(Exception):
    def __init__(self, key, asc, ascq):
        super().__init__(f"sense {key:X}/{asc:02X}/{ascq:02X}")
        self.key = key


class Quiet(Exception):
    """An answer stopped partway."""


def sync(f):
    """Makes sure that the file is on the Mac's disk, not only in a cache."""
    f.flush()
    try:
        fcntl.fcntl(f.fileno(), fcntl.F_FULLFSYNC)
    except (AttributeError, OSError):
        os.fsync(f.fileno())


class Map:
    """Areas of the image as (position, size, status), in ddrescue's format.

    '?' not tried, '+' done, '*' failed as a chunk, '/' failed, not every block tried, '-' bad."""

    def __init__(self, size, serial, image=""):
        self.areas = [(0, size, "?")]
        self.serial = serial
        self.image = image      # file name of the image it belongs to
        self.spares = None      # spare sectors left on each side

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
                 f"# zip image: {self.image}",
                 "# zip spares: " + " ".join(map(str, self.spares or ())),
                 "# current_pos  current_status  current_pass",
                 f"0x{todo[0] if todo else 0:08X}     {'?' if todo else '+'}               1",
                 "#      pos        size  status"]
        lines += [f"0x{p:08X}  0x{n:08X}  {s}" for p, n, s in self.areas]
        tmp = path.with_name(path.name + ".tmp")
        with open(tmp, "w") as f:
            f.write("\n".join(lines) + "\n")
            sync(f)
        os.replace(tmp, path)

    @classmethod
    def load(cls, path):
        notes, rows = {}, []
        try:
            for line in path.read_text().splitlines():
                if line.startswith("# zip "):
                    key, _, value = line[6:].partition(":")
                    notes[key] = value.strip()
                elif line.strip() and not line.startswith("#"):
                    rows.append(line.split())
            areas = [(int(p, 0), int(n, 0), s) for p, n, s in rows[1:]]
            spares = tuple(int(n) for n in notes.get("spares", "").split())
        except (ValueError, UnicodeDecodeError) as e:
            raise Problem(f"{path} is not a usable map file ({e})") from None
        end = 0
        for p, n, s in areas:
            if p != end or n <= 0 or n % BLOCK or s not in ("?", "*", "/", "-", "+"):
                raise Problem(f"{path} is not a usable map file (area at 0x{p:X})")
            end = p + n
        if not areas:
            raise Problem(f"{path} is not a usable map file (no areas)")
        m = cls(end, notes.get("serial", ""), notes.get("image", ""))
        m.areas = areas
        m.spares = spares if len(spares) == 2 else None
        return m


class Board:
    """The serial connection and the 'rescue serve' protocol."""

    def __init__(self, port):
        self.buf = b""
        self.serving = False
        self.unsure = False  # the drive may have the rescue settings
        try:
            self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            tty.setraw(self.fd)
            fcntl.ioctl(self.fd, termios.TIOCEXCL)  # no terminal may take our bytes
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

    def _bytes(self, n):
        while len(self.buf) < n:
            had = len(self.buf)
            if not select.select([self.fd], [], [], IDLE_S)[0]:
                raise Quiet
            self._fill(time.monotonic() + IDLE_S)
            if len(self.buf) == had:
                raise Quiet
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

    def _ended(self, line):
        """The session is over, and line is the first sign of it. Reads the console's
        last words up to its prompt and raises SessionLost."""
        text = line.encode("latin-1") + b"\n" + self.buf
        while not text.endswith(b"\n> ") and select.select([self.fd], [], [], 1)[0]:
            self.buf = b""
            self._fill(time.monotonic() + 1)
            text += self.buf
        self.buf = b""
        self.serving = False
        words = text.decode("latin-1").replace("\r", "")
        self._judge(words)
        lines = [w for w in words.split("\n") if w.strip(" >") and w != "ok" and not w.startswith("usage:")]
        raise SessionLost("; ".join(w.removeprefix("error: ") for w in lines) or "no reason given")

    def _judge(self, words):
        """Decides from the console's last words whether the settings are back."""
        if "could not confirm" in words or "may still have" in words or "FAULT" in words:
            self.unsure = True
        elif re.search(r"(ok|error: [^\n]*)\n", words) and "zipbridge" not in words:
            self.unsure = False

    def _answer(self, deadline):
        """The next answer line while serving."""
        line = self._line(deadline)
        # A banner or a prompt means that the session ended unseen, as after Mac sleep.
        if line == "ok" or line.startswith(("error:", "FAULT:", "The drive may still", "zipbridge ", "> ")):
            self._ended(line)
        return line

    def start(self):
        self._drain(0.5)
        self._send("\x15rescue serve\r")  # ^U clears a half-typed line
        deadline = time.monotonic() + ANSWER_S
        while True:
            line = self._line(deadline)
            if line.startswith("RESCUE "):
                break
            if line.startswith(("error:", "FAULT:", "The drive may still")):
                self._ended(line)
        self.serving = self.unsure = True
        words = line.split()
        if len(words) != 4 or words[1] != "1" or words[3] != str(BLOCK):
            raise Problem(f"this board speaks another protocol version ({line})")
        self.blocks = int(words[2])

    def read(self, block, count):
        for _ in range(MAX_TRIES):
            self._send(f"r {block} {count}\n")
            line = self._answer(time.monotonic() + ANSWER_S)
            words = line.split()
            if len(words) == 4 and words[0] == "E":
                raise ReadError(*(int(w, 16) for w in words[1:]))
            if len(words) == 4 and words[:3] == ["D", str(block), str(count)]:
                try:
                    data = self._bytes(count * BLOCK)
                    if f"{zlib.crc32(data):08x}" == words[3]:
                        return data
                except Quiet:
                    pass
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
        deadline = time.monotonic() + STOP_S
        # A data answer may still be on its way, and "ok" follows it without a line
        # break, so look for the console's last words and prompt in the raw bytes.
        tail = self.buf
        while not re.search(rb"(ok|error: [^\n]*)\r?\n(usage: [^\n]*\n)?> $", tail):
            self.buf = b""
            self._fill(deadline)
            tail = (tail + self.buf)[-1000:]
        self._judge(tail.decode("latin-1").replace("\r", ""))


class Health:
    """What the disk status page says, if it looks as expected."""

    def __init__(self, page, blocks):
        self.serial, self.spares = "", None  # "" = unknown
        if page and len(page) >= 40 and page[0] == 2 and int.from_bytes(page[5:9], "big") == blocks - 1:
            self.spares = int.from_bytes(page[13:15], "big"), int.from_bytes(page[17:19], "big")
            serial = page[22:40].decode("latin-1").strip()
            if serial.isascii() and serial.isprintable() and len(set(serial)) > 1:
                self.serial = serial


def find_port():
    ports = glob.glob("/dev/cu.usbmodem*")
    if len(ports) != 1:
        raise Problem("no board found; is it plugged in?" if not ports else
                      "more than one possible board; choose with --port: " + ", ".join(ports))
    return ports[0]


class Copy:
    def __init__(self, board, image, map_path, check_every, same_disk):
        self.board, self.image, self.map_path = board, image, map_path
        self.check_every, self.same_disk = check_every, same_disk
        self.file = self.map = None
        self.warned = False
        self.bad = self.since_check = self.new_bytes = 0
        self.saved_at = self.started = time.monotonic()

    def health(self):
        return Health(self.board.status(), self.board.blocks)

    def check_disk(self, health, m):
        """Is this the disk that the map belongs to?"""
        if m.size != self.board.blocks * BLOCK or (health.serial and m.serial and health.serial != m.serial):
            raise Problem(f"{self.map_path} belongs to a different disk")
        if not (health.serial and m.serial) and not self.same_disk:
            raise Problem("this disk has no usable serial number, so it can't be recognized; "
                          "if you are sure that it is the same disk, add --same-disk")

    def check_spares(self, health, m):
        """Stops when the drive has used up spare sectors since the last check, in any run."""
        old, new = m.spares, health.spares
        if new is None:
            if not self.warned:
                print("\nwarning: can't read how many spare sectors are left, so their use is not watched")
            self.warned = True
            return
        m.spares = new
        if old and (new[0] < old[0] or new[1] < old[1]):
            raise Problem(f"stopping: the drive is using up the disk's spare sectors ({old} -> {new}); "
                          "to go on anyway, run the same command again")

    def open(self):
        """Opens or creates the image and map, after checking that they belong together."""
        health = self.health()
        if self.map_path.resolve() == self.image.resolve():
            raise Problem("the image and the map can't be the same file")
        if self.map_path.exists():
            m = Map.load(self.map_path)
            if m.image != self.image.name:
                raise Problem(f"{self.map_path} belongs to another image ({m.image or 'unknown'})")
            if not self.image.exists():
                raise Problem(f"{self.map_path} exists, but its image {self.image} doesn't")
            if self.image.stat().st_size < max((p + n for p, n, s in m.areas if s == "+"), default=0):
                raise Problem(f"{self.image} is shorter than {self.map_path} says; it is not complete")
            self.check_disk(health, m)
            try:
                self.check_spares(health, m)
            except Problem:
                m.save(self.map_path)  # tell once; the next run goes on
                raise
            self.file = open(self.image, "r+b")
        elif self.image.exists():
            raise Problem(f"{self.image} already exists and has no map; choose another name")
        else:
            m = Map(self.board.blocks * BLOCK, health.serial, self.image.name)
            if not health.serial:
                print("warning: this disk has no usable serial number; don't change disks during the copy")
            self.check_spares(health, m)
            self.file = open(self.image, "xb")
        self.map = m
        self.save()

    def save(self):
        sync(self.file)  # the map must never claim more than the image holds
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
                if e.key not in (3, 4):  # not the disk's fault: not ready, aborted, ...
                    raise Problem(f"stopping: the drive reports a problem ({e})") from None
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
                self.check_spares(self.health(), self.map)
            self.progress()

    def run(self):
        """Copies until done, starting new sessions after link errors."""
        failures = 0
        while True:
            before = self.map.total("?")
            try:
                if not self.board.serving:
                    self.board.start()
                    health = self.health()
                    self.check_disk(health, self.map)
                    self.check_spares(health, self.map)
                self.pass_one()
                self.check_spares(self.health(), self.map)
                return
            except SessionLost as e:
                failures = 1 if self.map.total("?") < before else failures + 1
                print(f"\nthe board ended the session: {e}")
                if failures >= MAX_FAILURES:
                    raise Problem("stopping: the drive doesn't answer any more") from None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while data := f.read(1 << 20):
            h.update(data)
    return h.hexdigest()


def say(e):
    print(f"\n{e}", file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description="Copy a Zip disk to an image file. The disk is only read.")
    ap.add_argument("image", type=pathlib.Path)
    ap.add_argument("--port", help="default: the only /dev/cu.usbmodem*")
    ap.add_argument("--map", type=pathlib.Path, help="default: IMAGE.map")
    ap.add_argument("--check-every", type=int, default=512, metavar="CHUNKS",
                    help="how often to check the spare sectors (default 512 chunks = 16 MB)")
    ap.add_argument("--same-disk", action="store_true",
                    help="go on with a disk that has no usable serial number")
    args = ap.parse_args()
    map_path = args.map or args.image.with_name(args.image.name + ".map")
    if os.path.exists("/usr/bin/caffeinate"):  # no sleep while this program runs
        subprocess.Popen(["/usr/bin/caffeinate", "-i", "-w", str(os.getpid())], stdin=subprocess.DEVNULL,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    board = copy = None
    status = 2
    try:
        board = Board(args.port or find_port())
        try:
            board.start()
        except SessionLost as e:
            if "cancelled" not in str(e):
                raise
            board.start()  # that was the end of an earlier session
        copy = Copy(board, args.image, map_path, args.check_every, args.same_disk)
        copy.open()
        status = 1
        copy.run()
        status = 0 if copy.map.total("+") == copy.map.size else 1
    except (Problem, OSError) as e:
        say(e)
    except KeyboardInterrupt:
        print("\ninterrupted; run the same command again to go on")
    try:
        if copy and copy.map:
            copy.progress("\n")
            copy.save()
            copy.file.close()
            if status == 0 and args.image.stat().st_size != copy.map.size:
                raise Problem(f"{args.image} has the wrong size")
    except (Problem, OSError) as e:
        status = 1
        say(e)
    finally:
        if board:
            try:
                board.stop()
            except Problem as e:
                say(e)
            if board.unsure:
                say(POWER_ADVICE)
            board.close()
    if status == 0:
        print(f"complete: {args.image}\nSHA-256: {sha256(args.image)}")
    elif copy and copy.map:
        print(f"not complete; the map is {map_path}")
    return status


if __name__ == "__main__":
    sys.exit(main())
