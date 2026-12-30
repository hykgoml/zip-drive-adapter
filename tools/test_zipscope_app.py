"""Tests for zipscope.py (the ZipScope app) with sim_board, over HTTP. Build sim_board first; see test_zipimage.py.

"test_zipscope_app.py serve [fault=value ...]" starts the app with a simulated drive, for the page test and for trying it.
"""
import json
import os
import pathlib
import pty
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from unittest import mock

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import zipimage  # noqa: E402
import zipscope  # noqa: E402
from test_zipimage import Board, disk  # noqa: E402

APP = HERE / "zipscope.py"


class App:
    def __init__(self, folder, port):
        self.p = subprocess.Popen([sys.executable, str(APP), "--no-browser", "--folder", str(folder), "--port", port],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.url = self.p.stdout.readline().split()[-1]

    def request(self, path, body=None, **headers):
        """Status and content."""
        if body is not None:
            headers = {"X-ZipScope": "1", "Content-Type": "application/json", **headers}
            body = json.dumps(body).encode()
        try:
            with urllib.request.urlopen(urllib.request.Request(self.url + path, body, headers), timeout=20) as r:
                return r.status, r.read()
        except urllib.error.HTTPError as e:
            return e.code, e.read()

    def state(self, since=0):
        return json.loads(self.request(f"state?since={since}")[1])

    def do(self, action, **args):
        return self.request(action, args)[0]

    def wait(self, test, seconds=30):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            s = self.state()
            if test(s):
                return s
            time.sleep(0.05)
        raise AssertionError(f"timeout: {s}")

    def idle(self):
        return self.wait(lambda s: not s["busy"])

    def close(self, how=signal.SIGTERM):
        if self.p.poll() is None:
            self.p.send_signal(how)
        out = self.p.communicate(timeout=60)[0]
        return self.p.returncode, out


class AppTest(unittest.TestCase):
    def start(self, port=None, **faults):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.folder = pathlib.Path(self.dir.name) / "Zip Disks"
        self.board = None if port else Board(**faults)
        self.app = App(self.folder, port or self.board.port)
        self.addCleanup(self.finish)
        return self.app

    def finish(self, how=signal.SIGTERM):
        """Closes everything; returns the simulated drive's report."""
        if self.app:
            code, self.out = self.app.close(how)
            self.app = None
            self.assertNotIn("Traceback", self.out)
            if self.board:
                self.report = self.board.close()
                self.assertIn("mode=C816 errors=0", self.report)
                self.assertIn("selected=0", self.report)

    def copy(self, name="My disk", **args):
        self.assertEqual(self.app.do("check"), 200)
        self.assertEqual(self.app.idle()["drive"]["status"], "ready")
        self.assertEqual(self.app.do("copy", name=name, **args), 200)

    def test_check_copy_eject(self):
        app = self.start(blocks=640)
        s = app.state()
        self.assertTrue(s["board"])
        self.assertEqual((s["drive"]["status"], s["disks"], s["busy"]), ("unknown", [], ""))
        self.assertEqual(app.do("copy", name="x"), 409)  # not checked yet
        app.do("check")
        s = app.idle()
        self.assertEqual(s["drive"], {"status": "ready", "message": "", "blocks": 640, "spares": [126, 126], "copy": None})
        self.assertFalse(self.folder.exists())
        self.assertEqual(app.do("copy", name="My disk"), 200)
        s = app.idle()
        self.assertEqual((self.folder / "My disk.img").read_bytes(), disk(640))
        self.assertEqual(s["copy"]["result"], "complete")
        self.assertEqual((s["copy"]["name"], s["copy"]["done"], s["copy"]["size"]), ("My disk.img", 640 * 512, 640 * 512))
        self.assertEqual(s["disks"], [{"name": "My disk.img", "percent": 100.0, "bad": 0, "left": 0, "again": 0}])
        self.assertEqual(s["drive"]["copy"], "My disk.img")
        self.assertEqual(app.do("eject"), 200)
        s = app.idle()
        self.assertEqual((s["drive"]["status"], s["drive"]["message"]), ("unknown", "The disk was ejected."))
        self.assertEqual(app.do("copy", name="Other"), 409)
        app.do("eject")
        self.assertEqual(app.idle()["drive"]["status"], "error")  # nothing left to eject
        app.do("check")
        s = app.idle()
        self.assertEqual(s["drive"]["status"], "error")
        self.assertIn("no disk", s["drive"]["message"])

    def test_no_board(self):
        app = self.start(port="/dev/cu.does-not-exist")
        self.assertFalse(app.state()["board"])
        app.do("check")
        s = app.idle()
        self.assertEqual(s["drive"]["status"], "error")
        self.assertIn("does-not-exist", s["drive"]["message"])

    def test_changes_add_up_to_the_map(self):
        app = self.start(blocks=1280, bad=300, bad_count=3)
        self.copy()
        s = app.idle()
        self.assertEqual(s["copy"]["result"], "stopped")
        m = zipimage.Map(1280 * 512, "")
        for pos, size, status in s["copy"]["changes"]:
            m.set(pos, size, status)
        self.assertEqual(m.areas, zipimage.Map.load(self.folder / "My disk.img.map").areas)
        self.assertEqual(s["disks"][0]["bad"], 3)
        self.assertLess(s["disks"][0]["percent"], 100)
        self.assertTrue(any("could not be read" in line for line in s["copy"]["log"]))
        later = app.state(since=s["copy"]["next"])
        self.assertEqual(later["copy"]["changes"], [])
        self.assertEqual(app.state(since=s["copy"]["next"] - 1)["copy"]["changes"], s["copy"]["changes"][-1:])

    def test_limit_continue_and_last_resort(self):
        app = self.start(blocks=640, bad=200, bad_count=4)
        self.copy(max_errors=2)
        s = app.idle()
        self.assertEqual(s["copy"]["errors"], 2)
        self.assertGreater(s["disks"][0]["left"], 0)
        self.assertIn("to go easy on the drive", " ".join(s["copy"]["log"]))
        app.do("check")
        self.assertEqual(app.idle()["drive"]["copy"], "My disk.img")  # recognized
        self.assertEqual(app.do("copy", name="Other name"), 200)        # goes on with the known copy
        s = app.idle()
        self.assertEqual((s["copy"]["name"], s["disks"][0]["bad"]), ("My disk.img", 4))
        self.assertEqual((s["disks"][0]["left"], s["disks"][0]["again"]), (0, 4))
        self.assertEqual(app.do("copy", last_resort=True), 200)
        app.idle()
        self.assertEqual(len(zipimage.Map.load(self.folder / "My disk.img.map").damaged), 4)
        s = app.state()
        self.assertEqual(s["disks"][0]["again"], 0)  # each block gets one last resort
        self.assertIn("~", [c[2] for c in s["copy"]["changes"]])

    def test_pause_and_continue(self):
        app = self.start(blocks=6000)
        self.copy()
        app.wait(lambda s: s["copy"] and s["copy"]["done"] > 0)
        self.assertEqual(app.do("eject"), 409)
        self.assertEqual(app.do("check"), 409)
        self.assertEqual(app.do("quit"), 409)
        self.assertEqual(app.do("pause"), 200)
        app.do("pause")  # a second click does no harm
        s = app.idle()
        self.assertEqual(s["copy"]["result"], "paused")
        self.assertLess(s["copy"]["done"], 6000 * 512)
        self.assertEqual(app.do("pause"), 409)
        self.assertEqual(app.do("copy"), 200)
        self.assertEqual(app.idle()["copy"]["result"], "complete")
        self.assertEqual((self.folder / "My disk.img").read_bytes(), disk(6000))

    def test_closing_the_app_pauses_the_copy(self):
        for how in signal.SIGTERM, signal.SIGINT, signal.SIGHUP:
            app = self.start(blocks=6000)
            self.copy()
            app.wait(lambda s: s["copy"] and s["copy"]["done"] > 0)
            self.finish(how)
            m = zipimage.Map.load(self.folder / "My disk.img.map")
            self.assertGreater(m.total("+"), 0)

    def test_killed_app_stops_the_copy(self):
        app = self.start(blocks=6000)
        self.copy()
        done = app.wait(lambda s: s["copy"] and s["copy"]["done"] > 0)["copy"]["done"]
        app.p.kill()
        app.p.wait()
        time.sleep(3)
        self.finish()  # checks that the settings are restored
        copied = zipimage.Map.load(self.folder / "My disk.img.map").total("+")
        self.assertGreaterEqual(copied, done)  # saved, although nobody listens any more
        self.assertLess(copied, 6000 * 512)

    def test_quit(self):
        app = self.start()
        self.assertEqual(app.do("quit"), 200)
        self.assertEqual(app.p.wait(timeout=10), 0)

    def test_names(self):
        app = self.start(blocks=64)
        app.do("check")
        app.idle()
        for name in "", "a/b", "../x", ".hidden", "a\nb", "x" * 101, 5, None, "--port":
            self.assertEqual(app.do("copy", name=name), 400, repr(name))
        for n in 0, 101, "3", 1.5, True:
            self.assertEqual(app.do("copy", name="ok", max_errors=n), 400, repr(n))
        self.folder.mkdir()
        (self.folder / "Taken.img").write_bytes(b"precious")
        self.assertEqual(app.do("copy", name="Taken"), 409)
        self.assertEqual((self.folder / "Taken.img").read_bytes(), b"precious")
        self.assertEqual(app.do("copy", name="Fotos März 'x' $(a)"), 200)
        app.idle()
        self.assertTrue((self.folder / "Fotos März 'x' $(a).img").exists())

    def test_page_and_data(self):
        app = self.start(blocks=640)
        self.copy()
        app.idle()
        status, page = app.request("")
        self.assertEqual(status, 200)
        self.assertIn(b"connect-src 'self'", page)
        self.assertNotIn(b"connect-src", (HERE / "zipscope.html").read_bytes().split(b"<style>")[0])
        self.assertEqual(app.request("data/My%20disk.img?pos=512&size=1024"), (200, disk(640)[512:1536]))
        self.assertEqual(app.request("data/My%20disk.img?pos=327168&size=1024"), (200, disk(640)[327168:]))
        status, text = app.request("map/My%20disk.img")
        self.assertEqual(status, 200)
        self.assertIn(b"# zip image: My disk.img", text)
        for where in text, json.dumps(app.state()).encode():
            self.assertNotIn(b"SIMULATED", where)  # the serial number stays here
        secret = self.folder.parent / "secret.img"
        secret.write_bytes(b"secret")
        (self.folder / "link.img").symlink_to(secret)
        for path in ("data/..%2Fsecret.img?pos=0&size=9", "data/link.img?pos=0&size=9", "data/My%20disk.img.map?pos=0&size=9",
                     "data/none.img?pos=0&size=9", "map/none.img", "nothing", "../state"):
            self.assertEqual(app.request(path)[0], 404, path)
        for query in "", "?pos=0", "?pos=-1&size=1", "?pos=0&size=99999999", "?pos=x&size=1":
            self.assertEqual(app.request("data/My%20disk.img" + query)[0], 400, query)

    def test_only_this_page_may_ask(self):
        app = self.start()
        root = app.url.rstrip("/").rsplit("/", 1)[0]
        for url in root + "/", root + "/wrong/", root + "/wrong/state":
            with self.assertRaises(urllib.error.HTTPError) as e:
                urllib.request.urlopen(url, timeout=5)
            self.assertEqual(e.exception.code, 404)
        self.assertEqual(app.request("state?since=0", Host="evil.example")[0], 403)
        self.assertEqual(app.request("check", {}, **{"X-ZipScope": ""})[0], 403)
        self.assertEqual(app.request("check")[0], 404)  # GET does nothing
        self.assertEqual(app.state()["busy"], "")
        self.assertTrue(root.startswith("http://127.0.0.1:"))

    def test_warnings_are_told_apart_from_routine(self):
        app = self.start(blocks=640, bad=200, bad_count=2, **{"break": 78})  # the drive fails for good at read 78
        self.copy()
        s = app.idle()
        self.assertEqual((s["copy"]["result"], s["copy"]["warnings"]), ("stopped", []))
        self.assertEqual(s["disks"][0]["left"], 0)
        app.do("copy", last_resort=True)
        s = app.idle()
        while s["drive"]["status"] == "ready" and s["disks"][0]["again"]:
            app.do("copy", last_resort=True)
            s = app.idle()
        self.assertIn("may be failing", " ".join(s["copy"]["warnings"]))
        self.assertEqual(s["drive"]["status"], "unknown")  # nothing goes on without a new check

    def test_closing_the_window(self):
        """The terminal is gone, so printing fails; the copy must still be paused and waited for."""
        self.start(blocks=6000)
        self.app.close()
        master, slave = pty.openpty()
        p = subprocess.Popen([sys.executable, str(APP), "--no-browser", "--folder", str(self.folder), "--port", self.board.port],
                             stdin=slave, stdout=slave, stderr=slave, start_new_session=True)
        os.close(slave)
        self.app.p, line = p, b""
        while not line.endswith(b"\n"):
            line += os.read(master, 1000)
        self.app.url = line.decode().split()[-1]
        self.copy()
        done = self.app.wait(lambda s: s["copy"] and s["copy"]["done"] > 0)["copy"]["done"]
        os.close(master)
        p.send_signal(signal.SIGHUP)
        self.assertEqual(p.wait(timeout=30), 0)
        port = zipimage.Board(self.board.port)  # free already: nothing is left behind
        port.close()
        self.assertGreaterEqual(zipimage.Map.load(self.folder / "My disk.img.map").total("+"), done)
        self.app = None
        self.assertIn("mode=C816 errors=0", self.board.close())

    def test_pause_at_once(self):
        app = self.start(blocks=6000)
        for wait in 0, 0.1, 0.3, 0.6:
            self.copy()
            time.sleep(wait)
            self.assertEqual(app.do("pause"), 200)
            s = app.idle()
            self.assertEqual((s["copy"]["result"], s["drive"]["status"], s["copy"]["warnings"]), ("paused", "ready", []), wait)
            self.assertNotIn("Traceback", " ".join(s["copy"]["log"]))

    def test_disk_changed_after_the_check(self):
        with tempfile.TemporaryDirectory() as d:
            port = pathlib.Path(d) / "port"  # leads to one simulated drive, then to another
            first = Board(blocks=640, serial="DISKA1")
            port.symlink_to(first.port)
            app = self.start(port=str(port))
            app.do("check")
            app.idle()
            first.close()
            self.board = Board(blocks=640, serial="DISKB2")
            port.unlink()
            port.symlink_to(self.board.port)
            app.do("copy", name="Disk A")
            s = app.idle()
            self.assertIn("not the disk that was checked", " ".join(s["copy"]["warnings"]))
            self.assertFalse((self.folder / "Disk A.img").exists())

    def test_other_disks_are_not_mistaken_for_this_one(self):
        app = self.start(blocks=64)
        self.folder.mkdir()
        for name, serial, image in ("other", "SOMETHING0000001", "other.img"), ("renamed", "SIMULATED000000001", "before.img"):
            (self.folder / f"{name}.img").write_bytes(b"")
            zipimage.Map(64 * 512, serial, image).save(self.folder / f"{name}.img.map")
        app.do("check")
        self.assertIsNone(app.idle()["drive"]["copy"])

    def test_reported_blocks_are_in_the_image(self):
        app = self.start(blocks=2000)
        self.copy()
        want, since = disk(2000), 0
        while True:
            s = app.state(since)
            for pos, size, status in s["copy"]["changes"]:
                self.assertEqual(app.request(f"data/My%20disk.img?pos={pos}&size={size}")[1], want[pos:pos + size])
            since = s["copy"]["next"]
            if not s["busy"]:
                break
        self.assertGreater(since, 10)

    def test_size_of_a_short_image(self):
        app = self.start(blocks=640)
        self.copy()
        app.idle()
        os.truncate(self.folder / "My disk.img", 1000)
        with urllib.request.urlopen(app.url + "map/My%20disk.img") as r:
            self.assertEqual(r.headers["X-Image-Size"], "1000")

    def test_advice_when_settings_may_be_left(self):
        app = self.start(blocks=640, die=5, dead=1, no_restore=3)
        self.copy()
        self.assertIn(zipimage.POWER_ADVICE, app.idle()["copy"]["log"])
        app.close()
        self.app = None
        self.board.close()


class CheckTest(unittest.TestCase):
    def test_check_tells_when_settings_are_left(self):
        class LeftBoard:
            blocks, unsure = 640, False

            def __init__(self, port): pass
            def start(self): pass
            def status(self): return None
            def stop(self): self.unsure = True  # as when the board says that it could not confirm them
            def close(self): pass

        app = zipscope.App(pathlib.Path("/nowhere"), "port")
        with mock.patch.object(zipimage, "Board", LeftBoard):
            app.run(app.check)
        self.assertEqual((app.drive["status"], app.drive["message"]), ("error", zipimage.POWER_ADVICE))

    def test_pause_waits_until_the_copy_can_handle_it(self):
        app = zipscope.App(pathlib.Path("/nowhere"), "port")
        app.busy, app.process, app.ready = "copy", mock.Mock(), False
        app.pause()
        app.process.send_signal.assert_not_called()  # it would end the starting program
        app.heard({}, '{"ready": true}')
        app.process.send_signal.assert_called_once_with(signal.SIGINT)

    def test_interrupted_start_ends_the_session(self):
        """Pause can come after "rescue serve" was sent and before its answer."""
        for wait in 0, 0.02, 0.1, 0.5:
            sim = Board(blocks=640)
            board = zipimage.Board(sim.port)

            def interrupted(deadline):
                time.sleep(wait)
                raise KeyboardInterrupt

            with mock.patch.object(board, "_line", interrupted), self.assertRaises(KeyboardInterrupt):
                board.start()
            board.stop()
            self.assertFalse(board.unsure, wait)
            self.assertIn("ok", board.command("status", 5)[-1], wait)  # the console is back, so the session is over
            board.close()
            self.assertIn("mode=C816 errors=0", sim.close(), wait)

    def test_a_block_is_in_the_image_before_it_is_reported(self):
        with tempfile.TemporaryDirectory() as d:
            image = pathlib.Path(d) / "x.img"
            with open(image, "x+b") as f, mock.patch("builtins.print") as report:
                copy = zipimage.Copy.__new__(zipimage.Copy)
                copy.map, copy.file, copy.events = zipimage.Map(1024, "", "x.img"), f, True
                copy.new_bytes, copy.started, copy.errors = 512, 0, 0
                f.write(b"z" * 512)  # one block stays in Python's buffer
                seen = []
                report.side_effect = lambda *a, **k: seen.append(image.read_bytes())
                copy.progress()
            self.assertEqual(seen, [b"z" * 512])

    def test_unexpected_errors_are_shown(self):
        app = zipscope.App(pathlib.Path("/nowhere"), "port")
        app.busy = "check"
        app.run(lambda: 1 // 0)
        self.assertEqual((app.drive["status"], app.busy), ("error", ""))


class CommandTest(unittest.TestCase):
    def test_command_waits_for_its_own_prompt(self):
        """The console answers ^U with a prompt of its own, which must not count as the end."""
        ours, console = socket.socketpair()
        board = zipimage.Board.__new__(zipimage.Board)
        board.fd, board.buf = ours.fileno(), b""

        def answer():
            heard = b""
            while b"\r" not in heard:
                new = console.recv(100)
                heard += new
                if b"\x15" in new:
                    console.send(b"\r\n> ")
            time.sleep(0.4)
            for part in b"eject\r\n", b"Disk: ejec", b"ted\r\nok\r\n", b"> ":
                console.send(part)
                time.sleep(0.05)

        threading.Thread(target=answer, daemon=True).start()
        self.assertEqual(board.command("eject", 5), ["Disk: ejected", "ok"])
        ours.close()
        console.close()


def serve(faults):
    board = Board(**dict(f.split("=") for f in faults))
    with tempfile.TemporaryDirectory() as folder:
        app = App(pathlib.Path(folder) / "Zip Disks", board.port)
        print(app.url, flush=True)
        try:
            sys.stdin.read()  # until the caller goes away
        except KeyboardInterrupt:
            pass
        app.close()
        board.close()


if __name__ == "__main__":
    if sys.argv[1:2] == ["serve"]:
        serve(sys.argv[2:])
    else:
        unittest.main()
