"""Tests for zipimage.py against sim_board (the real firmware code and a simulated drive).

Build it first: cmake -S firmware/test -B firmware/test/build && cmake --build firmware/test/build
"""
import contextlib
import io
import os
import pathlib
import random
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

    def failures(self):
        return self.out.count("could not be read")

    def test_bad_blocks_are_narrowed_down(self):
        for key in 3, 4:
            self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=3, bad_key=key), 1, self.out)
            want = bytearray(disk(640))
            want[200 * 512:203 * 512] = bytes(3 * 512)
            self.assertEqual(self.image.read_bytes(), want)
            self.assertEqual(self.areas(), [(0, 200 * 512, "+"), (200 * 512, 3 * 512, "-"), (203 * 512, 437 * 512, "+")])
            self.assertEqual(self.failures(), 4)  # the chunk, both ends, the middle
            self.assertIn("bad blocks: 200-202", self.out)
            self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=3), 1, self.out)
            self.assertEqual(self.reads(), 0)  # nothing is tried twice
            self.image.unlink()
            self.map.unlink()

    def test_one_bad_block_costs_two_failures(self):
        for block in 192, 220, 255, 0, 639:
            self.assertEqual(self.run_tool(blocks=640, bad=block, bad_count=1), 1, self.out)
            self.assertEqual(self.failures(), 2)
            self.assertEqual(self.image.stat().st_size, 640 * 512)
            self.assertEqual([(p, n) for p, n, s in self.areas() if s != "+"], [(block * 512, 512)])
            self.image.unlink()
            self.map.unlink()

    def test_stops_after_max_errors_and_goes_on(self):
        faults = dict(blocks=1280, bad=300, bad_count=20)
        failures = 0
        for run in range(12):
            self.assertEqual(self.run_tool("--max-errors", "4", **faults), 1, self.out)
            failures += self.failures()
            if "to go easy on the drive" not in self.out:
                break
            self.assertEqual(self.failures(), 4)
        self.assertEqual(failures, 1 + 20)
        self.assertEqual([a for a in self.areas() if a[2] != "+"], [(300 * 512, 20 * 512, "-")])

    def test_jumps_ahead_after_a_failure(self):
        # 256-319 fails. The next run leaves 320-383 for last, although it is next.
        self.assertEqual(self.run_tool("--max-errors", "1", blocks=1280, bad=300, bad_count=70), 1, self.out)
        self.assertEqual(self.areas(), [(0, 256 * 512, "+"), (256 * 512, 64 * 512, "*"), (320 * 512, 960 * 512, "?")])
        self.assertEqual(self.run_tool("--max-errors", "1", blocks=1280, bad=300, bad_count=70), 1, self.out)
        self.assertEqual(self.failures(), 1)
        self.assertEqual(self.areas(), [(0, 256 * 512, "+"), (256 * 512, 128 * 512, "*"), (384 * 512, 896 * 512, "+")])

    def test_failing_drive_is_told_from_a_bad_spot(self):
        self.assertEqual(self.run_tool(**{"break": 5}), 1, self.out)
        self.assertIn("areas that were fine before", self.out)
        self.assertEqual(self.reads(), 5 + 2)
        self.assertEqual(self.areas(), [(0, 320 * 512, "+"), (320 * 512, 1728 * 512, "?")])

    def test_drive_that_returns_other_data_is_stopped(self):
        # Read 8 (blocks 448 to 511) fails; read 9 checks block 0 and gets a wrong bit.
        self.assertEqual(self.run_tool(blocks=640, bad=500, bad_count=1, flip=9), 1, self.out)
        self.assertEqual(self.reads(), 9)
        self.assertIn("different data", self.out)
        self.assertNotIn("*", [s for _, _, s in self.areas()])

    def test_nothing_readable(self):
        for key in 3, 4:
            self.assertEqual(self.run_tool(sense=key), 1, self.out)
            self.assertEqual(self.reads(), 3)  # and two other places
            self.assertEqual(self.areas(), [(0, 2048 * 512, "?")])

    def test_block_that_hangs_the_drive(self):
        self.assertEqual(self.run_tool(blocks=640, hang=200), 1, self.out)
        self.assertEqual([a for a in self.areas() if a[2] != "+"], [(200 * 512, 512, "-")])

    def test_last_resort_on_a_block_that_hangs_the_drive(self):
        self.assertEqual(self.run_tool("--last-resort", blocks=640, hang=200), 1, self.out)
        self.assertEqual(zipimage.Map.load(self.map).tried, {200})
        self.assertEqual(self.run_tool("--last-resort", blocks=640, hang=200), 1, self.out)
        self.assertEqual(self.reads(), 0)

    def test_last_resort_keeps_damaged_data_marked_bad(self):
        for key in 3, 4:
            faults = dict(blocks=640, bad=200, bad_count=2, bad_key=key)
            self.assertEqual(self.run_tool("--last-resort", **faults), 1, self.out)
            want = bytearray(disk(640))
            for b in 200, 201:
                want[b * 512 + 100:b * 512 + 108] = b"\xee" * 8
            self.assertEqual(self.image.read_bytes(), want)
            self.assertEqual([a for a in self.areas() if a[2] != "+"], [(200 * 512, 1024, "-")])
            self.assertIn("damaged data was saved for: 200-201", self.out)
            self.assertEqual(self.run_tool("--last-resort", **faults), 1, self.out)
            self.assertEqual(self.reads(), 0)
            self.image.unlink()
            self.map.unlink()

    def test_damaged_block_is_not_read_again_after_a_usb_error(self):
        self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=1), 1, self.out)
        self.assertEqual(self.run_tool("--last-resort", blocks=640, bad=200, bad_count=1, corrupt=1), 1, self.out)
        self.assertIn("damaged data was saved for: 200", self.out)
        self.assertEqual(self.reads(), 2)  # the block and the check of the drive

    def test_last_resort_settings_after_a_lost_session(self):
        self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=3), 1, self.out)
        self.assertEqual(self.run_tool("--last-resort", blocks=640, bad=200, bad_count=3, bad_retries=22, hang=201), 1,
                         self.out)
        self.assertEqual([a for a in self.areas() if a[2] != "+"], [(201 * 512, 512, "-")])

    def test_spares_are_checked_at_the_end(self):
        self.assertEqual(self.run_tool(blocks=640, spare_drop=5), 1, self.out)
        self.assertIn("spare", self.out)

    def test_advice_survives_a_failed_restart(self):
        self.assertEqual(self.run_tool(die=5, dead=1, no_restore=3, mode="8803"), 1, self.out)

    def test_last_resort_can_succeed(self):
        self.assertEqual(self.run_tool(blocks=640, bad=200, bad_count=2, bad_retries=22), 1, self.out)
        self.assertEqual(self.run_tool("--last-resort", blocks=640, bad=200, bad_count=2, bad_retries=22), 0, self.out)
        self.assertEqual(self.reads(), 2)
        self.assertEqual(self.image.read_bytes(), disk(640))

    def test_last_resort_without_data(self):
        self.assertEqual(self.run_tool("--last-resort", blocks=640, bad=200, bad_count=2, bad_key=4, bad_no_data=1), 1, self.out)
        self.assertNotIn("damaged data", self.out)
        self.assertEqual(self.run_tool("--last-resort", blocks=640, bad=200, bad_count=2, bad_key=4, bad_no_data=1), 1, self.out)
        self.assertEqual(self.reads(), 0)

    def test_stops_when_spares_drop(self):
        self.assertEqual(self.run_tool("--check-every", "8", spare_drop=10), 1, self.out)
        self.assertLess(self.reads(), 20)
        self.assertIn("spare", self.out)

    def test_new_session_after_a_link_error(self):
        self.assertEqual(self.run_tool(die=5, blocks=640), 0, self.out)
        self.assertEqual(self.image.read_bytes(), disk(640))

    def test_gives_up_on_a_dead_drive(self):
        self.assertEqual(self.run_tool(die=5, dead=1, blocks=640), 1, self.out)
        self.assertEqual(self.reads(), 5 + 3)  # twice in the same place, then the check, twice
        self.assertEqual(self.areas()[-1][2], "?")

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

        copy = zipimage.Copy(FakeBoard(), self.image, self.map, 1000, False, 10, False)
        with mock.patch.object(zipimage, "MAP_EVERY_S", -1), \
                mock.patch.object(zipimage, "sync", lambda f: events.append("sync")), \
                mock.patch.object(zipimage.Map, "save", lambda m, path: events.append(m.total("+"))), \
                contextlib.redirect_stdout(io.StringIO()):
            copy.open()
            copy.copy_chunks(jump=True)
        copy.file.close()
        self.assertEqual(events, ["sync", 0] + [e for n in range(1, 5) for e in ("sync", n * 64 * 512)])

    def test_no_board(self):
        p = subprocess.run([sys.executable, TOOL, self.image, "--port", "/dev/does-not-exist"], capture_output=True,
                           text=True)
        self.assertEqual(p.returncode, 2)
        self.assertNotIn("Traceback", p.stderr)
        self.assertFalse(self.image.exists())


class ModelBoard:
    """Stands in for the board and drive, for sequences that sim_board can't make."""

    def __init__(self, blocks=8192, bad=(), hang=()):
        self.blocks, self.bad, self.hang = blocks, set(bad), set(hang)
        self.serving, self.hard = True, False
        self.log = []            # (block, count, worked)
        self.failing_starts = 0  # after each hang
        self.starts_to_fail = 0
        self.on_read = lambda block, count: None

    def start(self):
        if self.starts_to_fail:
            self.starts_to_fail -= 1
            raise zipimage.SessionLost("not ready")
        self.serving, self.hard = True, False

    def last_resort(self):
        self.hard = True

    def status(self):
        page = bytearray(63)
        page[0] = 2
        page[5:9] = (self.blocks - 1).to_bytes(4, "big")
        page[14] = page[18] = 126
        page[22:40] = b"MODEL0000000000001"
        return bytes(page)

    def read(self, block, count):
        assert self.serving
        self.on_read(block, count)
        wanted = set(range(block, block + count))
        self.log.append((block, count, not wanted & (self.bad | self.hang)))
        if wanted & self.hang:
            self.serving = False
            self.starts_to_fail = self.failing_starts
            raise zipimage.SessionLost("hung")
        if wanted & self.bad:
            raise zipimage.ReadError(4, 0xE1, 0)
        return b"".join(b.to_bytes(4, "big") * 128 for b in range(block, block + count))

    def failed(self):
        return [(b, n) for b, n, ok in self.log if not ok]


class PassesTest(unittest.TestCase):
    """The order of reads, and what happens after failures."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.image = pathlib.Path(self.dir.name) / "m.img"
        self.map = pathlib.Path(self.dir.name) / "m.img.map"
        for patcher in (mock.patch.object(zipimage.time, "sleep"),
                        mock.patch.object(zipimage, "sync", lambda f: f.flush())):
            patcher.start()
            self.addCleanup(patcher.stop)
        random.seed(1)

    def copy(self, board, max_errors=1000, last_resort=False):
        """One run of the program. Returns how it ended."""
        board.serving, board.starts_to_fail = True, 0
        copy = zipimage.Copy(board, self.image, self.map, 512, False, max_errors, last_resort)
        out = io.StringIO()
        ended = None
        with contextlib.redirect_stdout(out):
            copy.open()
            try:
                copy.run()
            except (zipimage.Problem, KeyboardInterrupt) as e:
                ended = e
            copy.save()
        copy.file.close()
        self.out = out.getvalue()
        return ended

    def missing(self):
        return [(p // 512, n // 512, s) for p, n, s in zipimage.Map.load(self.map).areas if s != "+"]

    def test_jumps_grow_and_start_over(self):
        board = ModelBoard(bad=[*range(64, 1024), 4096])
        self.assertIsNone(self.copy(board))
        chunks = [b // 64 for b, n, _ in board.log if n == 64]
        self.assertEqual(chunks[:7], [0, 1, 3, 6, 11, 20, 21])  # jumps of 1, 2, 4, 8
        i = chunks.index(64)
        self.assertEqual(chunks[i + 1], 66)

    def test_trims_from_both_ends(self):
        board = ModelBoard(blocks=640, bad=[200, 210])
        self.assertIsNone(self.copy(board))
        singles = [b for b, n, _ in board.log if n == 1 and 192 <= b < 256]
        self.assertEqual(singles, [*range(192, 201), *range(255, 209, -1), *range(201, 210)])

    def test_hang_is_limited_whatever_the_restart_does(self):
        for failing in 0, 1, 2, 3, 100:
            board = ModelBoard(blocks=1024, hang=[300])
            board.failing_starts = failing
            for run in range(6):
                self.copy(board, max_errors=5)
                hangs = len(board.failed())
                self.assertLessEqual(hangs, 2 * (run + 1) + 2, failing)
                if self.missing() == [(300, 1, "-")]:
                    break
            if failing < 2:
                self.assertEqual(self.missing(), [(300, 1, "-")], failing)
            self.image.unlink()
            self.map.unlink()

    def test_gives_up_when_sessions_cannot_be_started(self):
        board = ModelBoard(blocks=1024, hang=[300])
        board.failing_starts = 10 ** 6
        self.assertIsInstance(self.copy(board), zipimage.Problem)
        self.assertEqual(10 ** 6 - board.starts_to_fail, zipimage.MAX_LOST - 1)
        self.assertEqual(len(board.failed()), 1)

    def test_interrupt_during_the_check_does_not_repeat_the_failed_read(self):
        board = ModelBoard(blocks=640, bad=[200])

        def interrupt(block, count):
            if board.log and not board.log[-1][2]:
                raise KeyboardInterrupt
        board.on_read = interrupt
        self.assertIsInstance(self.copy(board), KeyboardInterrupt)
        self.assertEqual(board.failed(), [(192, 64)])
        board.on_read = lambda block, count: None
        self.assertIsNone(self.copy(board))
        self.assertEqual(board.failed(), [(192, 64), (200, 1)])
        self.assertEqual(self.missing(), [(200, 1, "-")])

    def test_lost_session_during_the_check_does_not_repeat_the_failed_read(self):
        board = ModelBoard(blocks=640, bad=[200])
        lost = []

        def lose(block, count):
            if board.log and not board.log[-1][2] and not lost:
                lost.append(block)
                board.serving = False
                raise zipimage.SessionLost("hung")
        board.on_read = lose
        self.assertIsNone(self.copy(board))
        self.assertTrue(lost)
        self.assertEqual(board.failed(), [(192, 64), (200, 1)])

    def test_failures_are_saved_at_once(self):
        board = ModelBoard(blocks=640, bad=[200])
        maps = []

        def look(block, count):
            if board.log and not board.log[-1][2]:
                maps.append(self.map.read_text())  # what a crash during the check would leave
        board.on_read = look
        self.copy(board)
        self.assertIn(f"unconfirmed: {192 * 512} {64 * 512} *", maps[0])

    def test_failing_drive_marks_nothing_even_later(self):
        board = ModelBoard(blocks=640, bad=[200])

        def die(block, count):
            if board.log and not board.log[-1][2]:
                raise zipimage.ReadError(4, 0xE1, 0)
        self.copy(board, max_errors=1)  # the chunk is marked
        board.on_read = die
        self.assertIsInstance(self.copy(board), zipimage.Problem)
        self.assertNotIn("-", [s for _, _, s in self.missing()])
        self.assertIsNone(zipimage.Map.load(self.map).unconfirmed)  # the block may be fine
        board.on_read = lambda block, count: None
        self.assertIsNone(self.copy(board))
        self.assertEqual(self.missing(), [(200, 1, "-")])

    def test_checks_use_different_blocks_away_from_trouble(self):
        board = ModelBoard(bad=[*range(11), *range(3000, 3020)])
        self.assertIsNone(self.copy(board))
        checks = [board.log[i + 1][0] for i, (b, n, ok) in enumerate(board.log[:-1]) if not ok]
        for before, after in zip(checks, checks[1:]):
            self.assertGreaterEqual(abs(before - after), zipimage.FAR)
        for b in checks[2:]:
            self.assertGreater(min(abs(b - x) for x in board.bad), 32)

    def test_two_bad_areas_half_a_disk_apart(self):
        board = ModelBoard(bad=[*range(64), *range(4096, 4160)])
        self.assertIsNone(self.copy(board))
        self.assertEqual(self.missing(), [(0, 64, "-"), (4096, 64, "-")])

    def test_random_disks(self):
        """Whatever happens: runs end, failed reads aren't repeated, and the marks are true."""
        for seed in range(int(os.environ.get("SEEDS", 150))):
            rnd = random.Random(seed)
            blocks = rnd.choice([100, 640, 1000, 3000])
            spots = [range(s, s + rnd.choice([1, 2, 5, 70])) for s in rnd.sample(range(blocks), rnd.randint(0, 4))]
            bad = {b for s in spots for b in s if b < blocks}
            hang = set(rnd.sample(range(blocks), rnd.choice([0, 0, 1, 2])))
            board = ModelBoard(blocks, bad - hang, hang)

            def disturb(block, count):
                x = rnd.random()
                if x < 0.002:
                    raise KeyboardInterrupt
                if x < 0.004:
                    board.serving = False
                    raise zipimage.SessionLost("glitch")
            board.on_read = disturb
            resort = False
            for run in range(200):
                board.failing_starts = rnd.choice([0, 0, 1, 2])
                before = len(board.failed())
                limit = rnd.choice([1, 3, 10])
                ended = self.copy(board, max_errors=limit, last_resort=resort)
                self.assertLessEqual(len(board.failed()) - before, 2 * limit + 4, seed)
                if isinstance(ended, zipimage.DriveFailing) and "can't read other parts" in str(ended):
                    break  # too little left to compare with
                if ended is None:
                    if resort:
                        break
                    resort = True
            else:
                self.fail(f"seed {seed}: never finished")
            image = self.image.read_bytes()
            m = zipimage.Map.load(self.map)
            for p, n, s in m.areas:
                for b in range(p // 512, (p + n) // 512):
                    if s == "+":
                        self.assertNotIn(b, bad | hang, seed)
                        self.assertEqual(image[b * 512:b * 512 + 512], b.to_bytes(4, "big") * 128, seed)
                    elif s == "-":
                        self.assertIn(b, bad | hang, seed)
                    elif ended is None:
                        self.fail(f"seed {seed}: block {b} is still {s}")
            for read in set(board.failed()):
                hung = set(range(read[0], read[0] + read[1])) & hang
                # One try, one last resort, and by chance one check of the drive in an untried
                # area. Hangs come twice each, and again if a run ended between.
                self.assertLessEqual(board.failed().count(read), 10 if hung else 3, (seed, read))
            self.image.unlink()
            self.map.unlink()

    def test_map_of_the_previous_version(self):
        board = ModelBoard(blocks=2048, bad=[1100])
        good = b"".join(b.to_bytes(4, "big") * 128 for b in range(1088))
        self.image.write_bytes(good)
        self.map.write_text("# Mapfile. Created by zipimage.py\n# zip serial: MODEL0000000000001\n"
                            "# zip image: m.img\n# zip spares: 126 126\n0x00090000     ?               1\n"
                            "0x00000000  0x00088000  +\n0x00088000  0x00008000  *\n0x00090000  0x00070000  ?\n")
        self.assertIsNone(self.copy(board, max_errors=3))
        self.assertEqual(self.missing(), [(1100, 1, "-")])
        self.assertEqual(len(board.failed()), 1)
        self.assertEqual(self.image.stat().st_size, 2048 * 512)
        self.assertNotIn(0, [b for b, n, _ in board.log if n == 64])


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
