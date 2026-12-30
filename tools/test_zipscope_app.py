"""Tests for zipscope.py (the ZipScope app) with sim_board, over HTTP. Build sim_board first; see test_zipimage.py.

"test_zipscope_app.py serve [fault=value ...]" starts the app with a simulated drive, for the page test and for trying it.
"""
import json
import os
import pathlib
import signal
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import zipimage  # noqa: E402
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
        app.wait(lambda s: s["copy"] and s["copy"]["done"] > 0)
        app.p.kill()
        app.p.wait()
        time.sleep(3)
        self.finish()  # checks that the settings are restored
        self.assertLess(zipimage.Map.load(self.folder / "My disk.img.map").total("+"), 6000 * 512)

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

    def test_advice_when_settings_may_be_left(self):
        app = self.start(blocks=640, die=5, dead=1, no_restore=3)
        self.copy()
        self.assertIn(zipimage.POWER_ADVICE, app.idle()["copy"]["log"])
        app.close()
        self.app = None
        self.board.close()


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
