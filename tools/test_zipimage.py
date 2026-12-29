"""Tests for zipimage.py against sim_board (the real firmware code and a simulated drive).

Build it first: cmake -S firmware/test -B firmware/test/build && cmake --build firmware/test/build
"""
import contextlib
import io
import os
import pathlib
import pty
import re
import signal
import subprocess
import sys
import tempfile
import time
import tty
import unittest
from unittest import mock

HERE = pathlib.Path(__file__).resolve().parent
SIM = pathlib.Path(os.environ.get("SIM_BOARD", HERE.parent / "firmware/test/build/sim_board"))
TOOL = HERE / "zipimage.py"
sys.path.insert(0, str(HERE))
import zipimage  # noqa: E402

# Background jobs of a shell ignore Ctrl-C, and so would the programs started here.
signal.signal(signal.SIGINT, signal.default_int_handler)


def disk(blocks):
    """The simulated disk's contents, from the formula in fake_zip.c."""
    out = bytearray()
    for b in range(blocks):
        s = b * 7 + (b >> 8) * 13 + (b >> 16) * 31
        block = bytearray((s + i * 37 + (i >> 8)) & 0xFF for i in range(512))
        block[510:] = b"\x55\xaa"
        out += block
    return bytes(out)


class Board:
    """sim_board behind a pseudo-terminal."""

    def __init__(self, **faults):
        self.master, self.slave = pty.openpty()
        tty.setraw(self.slave)
        for _ in range(50):  # macOS: fails now and then while other terminals come and go
            try:
                self.port = os.ttyname(self.slave)
                break
            except OSError:
                time.sleep(0.01)
        env = dict(os.environ, **{"SIM_" + k.upper(): str(v) for k, v in faults.items()})
        self.sim = subprocess.Popen([SIM], stdin=self.master, stdout=self.master, stderr=subprocess.PIPE, env=env,
                                    text=True)
        os.close(self.master)

    def close(self):
        """Closes the port; returns the simulation's report."""
        os.close(self.slave)
        return self.sim.communicate(timeout=30)[1]


class ZipImageTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.image = pathlib.Path(self.dir.name) / "disk.img"
        self.map = pathlib.Path(self.dir.name) / "disk.img.map"

    def run_tool(self, *args, mode="C816", **faults):
        """Runs the program. Expects advice about the settings only if they weren't restored."""
        board = Board(**faults)
        p = subprocess.run([sys.executable, TOOL, self.image, "--port", board.port, *args], capture_output=True,
                           text=True, timeout=50)
        self.report = board.close()
        self.out = p.stdout + p.stderr
        self.assertIn(f"mode={mode} errors=0", self.report, self.out)
        self.assertIn("selected=0", self.report)
        self.assertEqual("turn its power off and on" in self.out, mode != "C816", self.out)
        self.assertNotIn("Traceback", self.out)
        return p.returncode

    def reads(self):
        return int(re.search(r"reads=(\d+)", self.report)[1])

    def areas(self):
        return zipimage.Map.load(self.map).areas

    def test_whole_disk(self):
        self.assertEqual(self.run_tool(), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(2048))
        self.assertEqual(self.areas(), [(0, 2048 * 512, "+")])
        self.assertEqual(self.reads(), 32)
        self.assertRegex(self.out, r"SHA-256: [0-9a-f]{64}")

    def test_size_not_a_multiple_of_the_chunk(self):
        self.assertEqual(self.run_tool(blocks=100), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(100))

    def test_usb_error_is_read_again(self):
        self.assertEqual(self.run_tool(corrupt=3, blocks=640), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(640))
        self.assertEqual(self.reads(), 10)  # the board sends it again without reading the disk

    def test_bad_blocks_are_marked_and_skipped(self):
        self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=3), 1, self.out)
        want = disk(640)
        got = self.image.read_bytes()
        self.assertEqual(len(got), len(want))
        self.assertEqual(got[:192 * 512], want[:192 * 512])
        self.assertEqual(got[256 * 512:], want[256 * 512:])
        self.assertEqual(self.areas(), [(0, 192 * 512, "+"), (192 * 512, 64 * 512, "*"), (256 * 512, 384 * 512, "+")])
        self.assertIn("could not be read", self.out)

    def test_stops_after_ten_bad_chunks(self):
        self.assertEqual(self.run_tool(bad=0, bad_count=2048), 1, self.out)
        self.assertEqual(self.reads(), 10)

    def test_stops_at_once_on_a_hardware_error(self):
        self.assertEqual(self.run_tool(sense=4), 1, self.out)
        self.assertEqual(self.reads(), 1)
        self.assertIn("hardware error", self.out)

    def test_stops_when_spares_drop(self):
        self.assertEqual(self.run_tool("--check-every", "8", spare_drop=10), 1, self.out)
        self.assertLess(self.reads(), 20)
        self.assertIn("spare", self.out)

    def test_new_session_after_a_link_error(self):
        self.assertEqual(self.run_tool(die=5, blocks=640), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(640))

    def test_gives_up_on_a_dead_drive(self):
        self.assertEqual(self.run_tool(die=5, dead=1, blocks=640), 1, self.out)
        self.assertEqual(self.reads(), 5 + 1)

    def test_interrupt_and_resume(self):
        board = Board(blocks=4096)
        p = subprocess.Popen([sys.executable, TOOL, self.image, "--port", board.port], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        while not (self.image.exists() and self.image.stat().st_size > 200 * 512):
            time.sleep(0.01)
        p.send_signal(signal.SIGINT)
        out = p.communicate(timeout=30)[0]
        self.assertEqual(p.returncode, 1, out)
        self.assertNotIn("Traceback", out)
        self.assertIn("mode=C816 errors=0", board.close())
        done = sum(size for _, size, s in self.areas() if s == "+")
        self.assertGreater(done, 0)
        self.assertLess(done, 4096 * 512)
        self.assertEqual(self.run_tool(blocks=4096), 0, self.out)
        self.assertEqual(self.reads(), 64 - done // (64 * 512))
        self.assertEqual(self.image.read_bytes(), disk(4096))

    def test_killed_program_leaves_settings_restored(self):
        board = Board(blocks=16384)
        p = subprocess.Popen([sys.executable, TOOL, self.image, "--port", board.port], stdout=subprocess.DEVNULL)
        while not (self.image.exists() and self.image.stat().st_size > 200 * 512):
            time.sleep(0.01)
        p.kill()
        p.wait()
        self.assertIn("mode=C816 errors=0", board.close())

    def test_other_disk_is_refused(self):
        self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=1, serial="AAAA1"), 1, self.out)
        before = self.image.read_bytes(), self.map.read_bytes()
        self.assertEqual(self.run_tool(blocks=640, serial="BBBB1"), 2, self.out)
        self.assertIn("different disk", self.out)
        self.assertEqual(self.reads(), 0)
        self.assertEqual((self.image.read_bytes(), self.map.read_bytes()), before)

    def test_existing_files_are_never_overwritten(self):
        self.image.write_bytes(b"precious")
        self.assertEqual(self.run_tool(), 2, self.out)
        self.assertEqual(self.image.read_bytes(), b"precious")
        self.image.unlink()
        self.map.write_text("garbage\n")
        self.assertEqual(self.run_tool(), 2, self.out)
        self.assertEqual(self.map.read_text(), "garbage\n")
        self.assertFalse(self.image.exists())

    def test_map_without_its_image_is_refused(self):
        self.assertEqual(self.run_tool(blocks=128), 0, self.out)
        self.image.unlink()
        self.assertEqual(self.run_tool(blocks=128), 2, self.out)
        self.assertFalse(self.image.exists())

    def test_finished_image_reads_nothing_again(self):
        self.assertEqual(self.run_tool(blocks=128), 0, self.out)
        self.assertEqual(self.run_tool(blocks=128), 0, self.out)
        self.assertEqual(self.reads(), 0)

    def test_cut_off_usb_data_is_asked_for_again(self):
        started = time.monotonic()
        self.assertEqual(self.run_tool(short=3, blocks=640), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(640))
        self.assertLess(time.monotonic() - started, 20)

    def test_says_when_settings_may_be_left_after_a_fault(self):
        started = time.monotonic()
        self.assertEqual(self.run_tool(fault=3, blocks=640, mode="8803"), 1, self.out)
        self.assertIn("simulated", self.out)
        self.assertLess(time.monotonic() - started, 20)

    def test_says_when_settings_could_not_be_restored(self):
        self.assertEqual(self.run_tool(no_restore=3, blocks=640, mode="8803"), 0, self.out)

    def test_says_when_the_board_vanishes(self):
        board = Board(blocks=16384)
        p = subprocess.Popen([sys.executable, TOOL, self.image, "--port", board.port], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        while not (self.image.exists() and self.image.stat().st_size > 200 * 512):
            time.sleep(0.01)
        os.close(board.slave)
        board.sim.kill()
        board.sim.communicate()
        out = p.communicate(timeout=20)[0]
        self.assertEqual(p.returncode, 1, out)
        self.assertNotIn("Traceback", out)
        self.assertIn("turn its power off and on", out)

    def test_other_drive_errors_do_not_mark_blocks_bad(self):
        for key in 2, 11:
            self.assertEqual(self.run_tool(blocks=128, sense=key), 1, self.out)
            self.assertEqual(self.reads(), 1)
            self.assertEqual(self.areas(), [(0, 128 * 512, "?")])
        self.assertEqual(self.run_tool(blocks=128), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(128))

    def test_disk_changed_during_the_copy(self):
        self.assertEqual(self.run_tool(blocks=640, swap=4), 1, self.out)
        self.assertIn("different disk", self.out)
        self.assertEqual(self.areas(), [(0, 256 * 512, "+"), (256 * 512, 384 * 512, "?")])

    def test_unknown_serial_is_not_resumed(self):
        self.assertEqual(self.run_tool(blocks=640, sense=2, serial=""), 1, self.out)
        self.assertIn("no usable serial number", self.out)
        self.assertEqual(self.run_tool(blocks=640, serial=""), 2, self.out)
        self.assertEqual(self.reads(), 0)
        self.assertEqual(self.run_tool("--same-disk", blocks=640, serial=""), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(640))

    def test_spares_used_up_between_runs(self):
        self.assertEqual(self.run_tool(blocks=640, sense=2), 1, self.out)
        self.assertEqual(self.run_tool(blocks=640, spares=120), 2, self.out)
        self.assertIn("spare", self.out)
        self.assertEqual(self.reads(), 0)
        self.assertEqual(self.run_tool(blocks=640, spares=120), 0, self.out)  # told once; the user goes on

    def test_image_shorter_than_its_map_is_refused(self):
        self.assertEqual(self.run_tool(blocks=128), 0, self.out)
        os.truncate(self.image, 1000)
        self.assertEqual(self.run_tool(blocks=128), 2, self.out)
        self.assertEqual(self.image.stat().st_size, 1000)

    def test_map_of_another_image_is_refused(self):
        self.assertEqual(self.run_tool(blocks=128), 0, self.out)
        other = self.image.with_name("precious.img")
        other.write_bytes(b"p" * 128 * 512)
        first, self.image = self.image, other
        self.assertEqual(self.run_tool("--map", str(self.map), blocks=128), 2, self.out)
        self.assertEqual(other.read_bytes(), b"p" * 128 * 512)
        self.image = first.with_name("new.img")
        self.assertEqual(self.run_tool("--map", str(self.image), blocks=128), 2, self.out)
        self.assertFalse(self.image.exists())

    def test_oldest_supported_python(self):
        python = "/usr/bin/python3"
        if not os.path.exists(python):
            self.skipTest("no system Python")
        board = Board(blocks=128)
        p = subprocess.run([python, TOOL, self.image, "--port", board.port], capture_output=True, text=True, timeout=50)
        board.close()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("SHA-256", p.stdout)

    def test_map_is_saved_along_the_way_after_the_data(self):
        events = []

        class FakeBoard:
            blocks = 256
            serving = True

            def status(self):
                return None

            def read(self, block, count):
                return bytes(count * 512)

        copy = zipimage.Copy(FakeBoard(), self.image, self.map, 1000, False)
        with mock.patch.object(zipimage, "MAP_EVERY_S", -1), \
                mock.patch.object(zipimage, "sync", lambda f: events.append("sync")), \
                mock.patch.object(zipimage.Map, "save", lambda m, path: events.append(m.total("+"))), \
                contextlib.redirect_stdout(io.StringIO()):
            copy.open()
            copy.pass_one()
        copy.file.close()
        self.assertEqual(events, ["sync", 0] + [e for n in range(1, 5) for e in ("sync", n * 64 * 512)])

    def test_no_board(self):
        p = subprocess.run([sys.executable, TOOL, self.image, "--port", "/dev/does-not-exist"], capture_output=True,
                           text=True)
        self.assertEqual(p.returncode, 2)
        self.assertNotIn("Traceback", p.stderr)
        self.assertFalse(self.image.exists())


class MapTest(unittest.TestCase):
    def test_ddrescue_format_round_trip(self):
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d) / "m"
            m = zipimage.Map(1000 * 512, "SERIAL")
            m.set(0, 64 * 512, "+")
            m.set(64 * 512, 64 * 512, "*")
            m.save(path)
            lines = [line for line in path.read_text().splitlines() if not line.startswith("#")]
            self.assertEqual(lines, ["0x00010000     ?               1", "0x00000000  0x00008000  +",
                                     "0x00008000  0x00008000  *", "0x00010000  0x0006D000  ?"])
            again = zipimage.Map.load(path)
            self.assertEqual((again.areas, again.serial), (m.areas, "SERIAL"))

    def test_set_splits_and_merges(self):
        m = zipimage.Map(100, "")
        m.set(10, 10, "+")
        m.set(30, 10, "+")
        self.assertEqual(m.areas, [(0, 10, "?"), (10, 10, "+"), (20, 10, "?"), (30, 10, "+"), (40, 60, "?")])
        m.set(20, 10, "+")
        self.assertEqual(m.areas, [(0, 10, "?"), (10, 30, "+"), (40, 60, "?")])
        m.set(0, 100, "-")
        self.assertEqual(m.areas, [(0, 100, "-")])

    def test_interrupt_never_leaves_a_broken_map(self):
        before = [(0, 10, "+"), (10, 90, "?")]
        after = [(0, 20, "+"), (20, 80, "?")]
        for stop_at in range(1, 200):
            m = zipimage.Map(100, "")
            m.areas = list(before)
            lines = 0

            def trace(frame, event, arg):
                nonlocal lines
                if frame.f_code is not zipimage.Map.set.__code__:
                    return None
                lines += event == "line"
                if lines == stop_at:
                    raise KeyboardInterrupt
                return trace

            sys.settrace(trace)
            try:
                m.set(10, 10, "+")
            except KeyboardInterrupt:
                pass
            finally:
                sys.settrace(None)
            self.assertIn(m.areas, (before, after), f"interrupted at line {stop_at}")
            if lines < stop_at:
                return
        self.fail("set() never finished")

    def test_broken_maps_are_rejected(self):
        head = "0x0 ? 1\n"
        for text in ["", head, head + "0x0 0x200 +\n0x400 0x200 ?\n", head + "0x200 0x200 +\n",
                     head + "0x0 0x200 X\n", head + "0x0 0x0 +\n", "junk\n", head + "0x0 0x201 +\n"]:
            with tempfile.TemporaryDirectory() as d:
                path = pathlib.Path(d) / "m"
                path.write_text(text)
                with self.assertRaises(zipimage.Problem, msg=repr(text)):
                    zipimage.Map.load(path)


if __name__ == "__main__":
    unittest.main()
