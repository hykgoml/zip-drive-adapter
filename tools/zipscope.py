#!/usr/bin/env python3
"""The ZipScope app: check, copy and eject Zip disks from the browser.

    python3 zipscope.py

Serves zipscope.html to this computer only, and runs zipimage.py for the copies.
Spec: docs/superpowers/specs/2026-12-29-zipscope-app-design.md
"""
import argparse
import glob
import http.server
import json
import os
import pathlib
import re
import secrets
import signal
import subprocess
import sys
import threading
import urllib.parse
import webbrowser

import zipimage

HERE = pathlib.Path(__file__).resolve().parent
MOST_DATA = 1 << 22  # bytes per request
ROUTINE = re.compile(r"blocks? \d.* could not be read|bad blocks: |damaged data was saved|everything else has|not complete; |"
                     r"complete: |SHA-256: |interrupted; |stopping after \d+ failed reads")
CLOSE_S = 90         # longer than zipimage.py needs to give up on a drive


class Refused(Exception):
    """An action that isn't possible: HTTP status and reason."""


class App:
    """What the drive is doing. One action at a time."""

    def __init__(self, folder, port):
        self.folder, self.port = folder, port
        self.lock = threading.RLock()
        self.busy = ""        # "check", "copy" or "eject"
        self.worker = None
        self.process = None   # the running zipimage.py
        self.ready = False    # it handles a pause
        self.pausing = False
        self.serial = ""      # of the disk that was checked; never sent to the page
        self.closing = threading.Event()
        self.drive = self.unknown()
        self.copy = None
        self.known = {}       # map path -> (time and size, map)

    @staticmethod
    def unknown(status="unknown", message=""):
        return {"status": status, "message": message, "blocks": 0, "spares": None, "copy": None}

    # ---- the folder

    def image(self, name):
        """The path of an image in the folder, or None."""
        path = self.folder / name
        if name != path.name or not name.endswith(".img") or path.is_symlink() or not path.is_file():
            return None
        return path

    def load_map(self, image):
        path = image.with_name(image.name + ".map")
        try:
            st = path.stat()
            key = st.st_mtime_ns, st.st_size, st.st_ino
            if self.known.get(path, (None,))[0] != key:
                self.known[path] = key, zipimage.Map.load(path)
            return self.known[path][1]
        except (OSError, zipimage.Problem):
            return None

    def images(self):
        try:
            names = sorted(p.name for p in self.folder.iterdir())
        except OSError:
            return []
        return [p for p in map(self.image, names) if p]

    def disks(self):
        """The copies. Bytes left: not tried, or not narrowed down. Again: bad blocks that had no last resort."""
        out = []
        for p in self.images():
            m = self.load_map(p)
            if not m:
                out.append({"name": p.name, "percent": None, "bad": 0, "left": 0, "again": 0})
                continue
            bad = m.total("-") // zipimage.BLOCK
            out.append({"name": p.name, "percent": int(m.total("+") * 1000 / m.size) / 10, "bad": bad,
                        "left": m.size - m.total("+") - m.total("-"), "again": max(0, bad - len(m.tried))})
        return out

    # ---- actions

    def state(self, since):
        with self.lock:
            copy = self.copy and dict(self.copy, changes=self.copy["changes"][since:], next=len(self.copy["changes"]))
            return {"board": os.path.exists(self.port) if self.port else bool(glob.glob("/dev/cu.usbmodem*")),
                    "busy": self.busy, "pausing": self.pausing, "drive": self.drive, "copy": copy, "disks": self.disks(),
                    "folder": re.sub(f"^{re.escape(str(pathlib.Path.home()))}(?=/)", "~", str(self.folder))}

    def begin(self, what, work, *args):
        with self.lock:
            if self.busy or self.closing.is_set():
                raise Refused(409, "the drive is busy")
            self.busy = what
            self.worker = threading.Thread(target=self.run, args=(work, *args), daemon=False)
            self.worker.start()

    def run(self, work, *args):
        try:
            work(*args)
        except Exception as e:  # whatever it is, the page must not go on showing the old state
            with self.lock:
                self.drive = self.unknown("error", str(e) or repr(e))
        finally:
            with self.lock:
                self.busy = ""
                self.pausing = False

    def with_board(self, work):
        """Calls work(board), then ends the session and closes the port."""
        board = zipimage.Board(self.port or zipimage.find_port())
        try:
            try:
                result = work(board)
            finally:
                board.stop()
            if board.unsure:
                raise zipimage.Problem(zipimage.POWER_ADVICE)
            return result
        except zipimage.Problem as e:
            if board.unsure and zipimage.POWER_ADVICE not in str(e):
                raise zipimage.Problem(f"{e}; {zipimage.POWER_ADVICE}") from None
            raise
        finally:
            board.close()

    def check(self):
        def look(board):
            try:
                board.start()
            except zipimage.SessionLost as e:
                if "cancelled" not in str(e):
                    raise
                board.start()  # that was the end of an earlier session
            return board.blocks, zipimage.Health(board.status(), board.blocks)

        blocks, health = self.with_board(look)
        found = None
        for p in self.images():
            m = self.load_map(p)
            if m and health.serial and m.serial == health.serial and m.size == blocks * zipimage.BLOCK \
                    and m.image == p.name:  # zipimage.py refuses renamed images
                found = p.name
        with self.lock:
            self.serial = health.serial
            self.drive = dict(self.unknown("ready"), blocks=blocks, spares=health.spares, copy=found)

    def eject(self):
        lines = self.with_board(lambda board: board.command("eject", 60))
        if "Disk: ejected" not in lines:
            raise zipimage.Problem("; ".join(w[7:] if w.startswith("error: ") else w for w in lines) or "no answer")
        with self.lock:
            self.drive = self.unknown(message="The disk was ejected.")

    def start_copy(self, name=None, max_errors=zipimage.MAX_ERRORS, last_resort=False):
        with self.lock:
            if type(max_errors) is not int or not 1 <= max_errors <= 100 or type(last_resort) is not bool:
                raise Refused(400, "the limit for failed reads must be 1 to 100")
            if self.busy:
                raise Refused(409, "the drive is busy")
            if self.drive["status"] != "ready":
                raise Refused(409, "check the drive first")
            if self.drive["copy"]:
                image = self.folder / self.drive["copy"]
            else:
                if type(name) is not str or not re.fullmatch(r"[^/:\\\x00-\x1f\x7f.-][^/:\\\x00-\x1f\x7f]{0,99}", name):
                    raise Refused(400, "this name can't be used")
                image = self.folder / f"{name}.img"
                if os.path.lexists(image) or os.path.lexists(f"{image}.map"):
                    raise Refused(409, "there is already a copy with this name")
                self.folder.mkdir(parents=True, exist_ok=True)
            # A new list: the page may still be asking about the last copy's.
            before = self.copy["run"] if self.copy else 0
            self.copy = {"run": before + 1, "name": image.name, "done": 0, "size": 0, "rate": 0, "left": 0, "errors": 0,
                         "changes": [], "log": [], "warnings": [], "result": ""}
            self.begin("copy", self.run_copy, image, max_errors, last_resort)

    def run_copy(self, image, max_errors, last_resort):
        copy = self.copy
        code = 2
        try:
            args = [sys.executable, "-u", str(HERE / "zipimage.py"), "--events", "--max-errors", str(max_errors),
                    "--port", self.port or zipimage.find_port(), *(["--last-resort"] if last_resort else []), "--", str(image)]
            with self.lock:
                # In a session of its own, so that Ctrl-C in the window reaches only this program.
                self.ready = False
                self.process = subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                                stderr=subprocess.STDOUT, start_new_session=True,
                                                env=dict(os.environ, ZIPSCOPE_SERIAL=self.serial))
            for line in self.process.stdout:
                self.heard(copy, line.decode(errors="replace").strip())
            code = self.process.wait()
        except (zipimage.Problem, OSError) as e:
            self.heard(copy, str(e))
        with self.lock:
            self.process = None
            copy["result"] = "complete" if code == 0 else "paused" if self.pausing else "stopped" if code == 1 else "failed"
            if copy["warnings"] or (code not in (0, 1) and not self.pausing):
                self.drive = self.unknown()  # a new check comes first
            elif self.image(image.name):
                self.drive = dict(self.drive, copy=image.name)

    def heard(self, copy, line):
        """One line from zipimage.py: a report, or words for the person."""
        with self.lock:
            if line.startswith("{"):
                try:
                    news = json.loads(line)
                except ValueError:
                    return  # cut short by a pause; the map has it all
                if "ready" in news:
                    self.ready = True
                    if self.pausing:
                        self.process.send_signal(signal.SIGINT)
                    return
                copy["changes"] += news.pop("changes")
                spares = news.pop("spares")
                if spares:
                    self.drive = dict(self.drive, spares=spares)
                copy.update(news)
            elif line:
                copy["log"] = (copy["log"] + [line])[-200:]
                if not ROUTINE.match(line):  # anything unusual counts as a warning, so that none gets lost
                    copy["warnings"] = (copy["warnings"] + [line])[-10:]

    def pause(self):
        with self.lock:
            if self.busy != "copy":
                raise Refused(409, "nothing is being copied")
            if not self.pausing:  # a second signal could interrupt the saving
                self.pausing = True
                if self.process and self.ready:  # otherwise when it is
                    self.process.send_signal(signal.SIGINT)

    def quit(self):
        with self.lock:
            if self.busy:
                raise Refused(409, "the drive is busy")
            self.closing.set()

    def close(self):
        """Waits for the drive to finish; pauses a copy."""
        with self.lock:
            self.closing.set()
            worker = self.worker
            if self.busy == "copy":
                self.pause()
        if worker and worker.is_alive():
            try:
                print("waiting for the drive...", flush=True)
            except OSError:
                os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())  # the window is gone
            worker.join(CLOSE_S)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 60

    def log_message(self, *args):
        pass

    def answer(self, status, content=b"", kind="text/plain; charset=utf-8", **headers):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(content)))
        for name, value in headers.items():
            self.send_header(name.replace("_", "-"), value)
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")  # the address holds the key
        self.send_header("X-Frame-Options", "DENY")
        self.end_headers()
        self.wfile.write(content)

    def where(self):
        """The path after the key, and the query. Answers and returns None if this isn't our page."""
        url = urllib.parse.urlsplit(self.path)
        start = f"/{self.server.key}/"
        if self.headers.get("Host") != f"127.0.0.1:{self.server.server_port}":
            self.answer(403)
        elif not secrets.compare_digest(url.path[:len(start)].encode(), start.encode()):
            self.answer(404)
        else:
            return url.path[len(start):], dict(urllib.parse.parse_qsl(url.query))
        return None

    def do_GET(self):
        found = self.where()
        if not found:
            return
        (path, query), app = found, self.server.app
        what, _, name = path.partition("/")
        try:
            if path == "":
                page = (HERE / "zipscope.html").read_text(encoding="utf-8")
                # Only this copy of the page may ask the server.
                page = page.replace("default-src 'none';", "default-src 'none'; connect-src 'self';", 1)
                self.answer(200, page.encode(), "text/html; charset=utf-8")
            elif path == "state":
                self.answer(200, json.dumps(app.state(max(0, int(query.get("since", 0))))).encode(), "application/json")
            elif what in ("data", "map") and (image := app.image(urllib.parse.unquote(name))):
                if what == "data":
                    pos, size = int(query["pos"]), int(query["size"])
                    if pos < 0 or not 0 <= size <= MOST_DATA:
                        raise ValueError
                    with open(image, "rb") as f:
                        f.seek(pos)
                        self.answer(200, f.read(size), "application/octet-stream")
                else:
                    text = image.with_name(image.name + ".map").read_text(encoding="utf-8")
                    self.answer(200, re.sub(r"(?m)^# zip serial:.*\n", "", text).encode(),
                                X_Image_Size=str(image.stat().st_size))  # after the map: it only grows
            else:
                self.answer(404)
        except (KeyError, ValueError):
            self.answer(400)
        except ConnectionError:
            pass
        except OSError:
            self.answer(404)

    def do_POST(self):
        found = self.where()
        if not found:
            self.close_connection = True
            return
        app = self.server.app
        actions = {"check": lambda: app.begin("check", app.check), "eject": lambda: app.begin("eject", app.eject),
                   "pause": app.pause, "quit": app.quit, "copy": app.start_copy}
        try:
            size = int(self.headers.get("Content-Length") or 0)
            if self.headers.get("X-ZipScope") != "1" or not 0 <= size <= 10000:  # no other page can send this header
                self.close_connection = True
                raise Refused(403, "not from ZipScope")
            args = json.loads(self.rfile.read(size) or b"{}")
            if found[0] not in actions:
                raise Refused(404, "no such action")
            actions[found[0]](**args)
            self.answer(200)
        except Refused as e:
            self.answer(e.args[0], e.args[1].encode())
        except (TypeError, ValueError):
            self.answer(400, b"not a usable request")
        except ConnectionError:
            pass
        except OSError as e:
            self.answer(500, str(e).encode())


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], (ConnectionError, TimeoutError)):  # the browser went away
            super().handle_error(request, client_address)


def main():
    ap = argparse.ArgumentParser(description="Check, copy and eject Zip disks from the browser.")
    ap.add_argument("--folder", type=pathlib.Path, default=pathlib.Path.home() / "Documents" / "Zip Disks",
                    help="where the copies are (default: %(default)s)")
    ap.add_argument("--port", help="default: the only /dev/cu.usbmodem*")
    ap.add_argument("--no-browser", action="store_true", help="only print the address")
    args = ap.parse_args()
    app = App(args.folder.expanduser().absolute(), args.port)
    signals = []  # an Event could lock up if set while the same thread waits for it
    for s in signal.SIGINT, signal.SIGTERM, signal.SIGHUP:
        signal.signal(s, lambda s, _: signals.append(s))
    server = Server(("127.0.0.1", 0), Handler)
    server.app, server.key = app, secrets.token_urlsafe(16)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_port}/{server.key}/"
    print(f"ZipScope is running at {url}", flush=True)
    if not args.no_browser:
        print("Close it with the Quit button on the page, or with Ctrl-C here.", flush=True)
        webbrowser.open(url)
    while not signals and not app.closing.wait(0.5):
        pass
    app.close()
    server.shutdown()


if __name__ == "__main__":
    main()
