# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

# Zip Drive Adapter: RP2350 PPA→USB bridge

Goal: plug a **parallel-port Iomega Zip 100** into a modern machine over USB. A Pico 2 talks the Zip's PPA protocol on the parallel side and shows up as a USB mass-storage device.

## Background
- A parallel Zip is a SCSI Zip with an Iomega PPA-3 bridge chip inside. The reference for the protocol is Linux `drivers/scsi/ppa.c` (and `imm.c` for the Zip Plus).
- USB→parallel cables (DB25/Centronics) can't work: they're printer-class only, not a real IEEE 1284 port.
- Level shifters that were ruled out: TXS0108E and BSS138 MOSFET boards (auto-direction or 10k pull-ups, too weak and slow for the cable), and the SN74LS245 (its output high is unsafe for 3.3V inputs).
- Related prior art: LPT100 (a PIC32 ZIP100 *emulator*, which is the reverse direction), and ZuluSCSI RP2040 USB-MSC firmware (for SCSI Zip drives).


### BOM
| Ref | Part | Notes |
|---|---|---|
| U4 | Pico 2 (RP2350) | USB at the left board edge |
| U1 | SN74LVC245AN | Data. DIR=GP17 (high = Pico→drive), OE#=GP18 |
| U2 | SN74LVC245AN | Control out. DIR tied to 3V3, OE#=GP19 |
| U3 | SN74LVC245AN | Status in. DIR tied to GND, OE#=GP19 |
| R1–R8 | 100Ω | Data series resistors, cable side |
| R9–R13 | 10k | Status pull-ups to 3V3 |
| R14–R15 | 10k | OE# pull-ups (buffers disabled at boot) |
| C1–C3 | 100nF | Decoupling |
| D1–D4 | 3mm LED, THT | PWR (green), READY (yellow), READ (green), WRITE (red). 2.0–2.2V types are most predictable; 3.0–3.2V types (blue, white, many kit greens) are safe but vary in brightness |
| R16–R19 | 470Ω | LED series resistors (standing / vertical mount, 2.54mm pitch); about 2–3mA each |
| J1 | DB25 female, right angle | Plugs directly into the Zip's "zip" port, which is male (checked on a Z100P2), or through a straight-through male–female cable |

All LVC245s run on 3V3 (inputs are 5V-tolerant). Use DIP sockets.

### GPIO map
| GPIO | Signal | DB25 pin |
|---|---|---|
| GP0 | /ACK (in) | 10 |
| GP1 | BUSY (in) | 11 |
| GP2 | PE (in) | 12 |
| GP3 | SELECT (in) | 13 |
| GP4 | /ERROR (in) | 15 |
| GP5–GP12 | D0–D7 (bidir, contiguous for PIO) | 2–9 |
| GP13 | /STROBE (out) | 1 |
| GP14 | /AUTOFD (out) | 14 |
| GP15 | /INIT (out) | 16 |
| GP16 | /SELIN (out) | 17 |
| GP17 | Data buffer DIR | — |
| GP18 | Data buffer OE# | — |
| GP19 | Ctrl/status buffers OE# | — |
| GP20 | READ LED D3 (high = on) | — |
| GP21 | WRITE LED D4 (high = on) | — |
| GP22 | READY LED D2 (high = on) | — |
DB25 pins 18–25 are GND.

## Status (2026-12-28)
- **Hardware:** the first v0.6 board is assembled and passed `walk` and loopback passes A–D, with no board faults found. Results are in `firmware/BRINGUP.md`. Copper is frozen: any board fix goes into v0.7.
- **Still open from bring-up:** `pattern` with a logic analyzer (step 8), and confirming by eye that the READ and WRITE LEDs light.
- **For v0.7 (silkscreen only):** resistor labels sit to the right of their part, inside the next one's outline; R16–R19 have no visible labels.
- **Bring-up firmware: done.** It is in `firmware/` (PR #1).
  - It is a USB serial console for testing the board.
  - Commands: `info`, `status`, `ctrl`, `data`, `oe`, `dir`, `leds`, `walk [ms] [force]`, `pattern [force]`, `scan` (DB25 loopback mapper), `zip [force]` (find the Zip and read its ID), `disk [force]`, `read <block> [force]`, `eject [force]`, `features [force]`, `rescue <check|serve> [force]`, `help [scan]`.
  - Source is portable C behind `gpio_hal.h` and `io.h`. The host tests (`firmware/test/`, ctest with ASan/UBSan; use `ctest -j8`) run it against a fake board, a fake serial port and a simulated Zip (`fake_zip`). The RP2350 build uses Pico SDK 2.3.1 with CMake and Ninja.
  - Bus safety:
    - Buffers stay off at power-up.
    - The data direction changes only while the data buffer is off (OE# high).
    - `scan` samples with interrupts off, so lines fight for at most about 10 µs.
    - If two outputs are driving against each other, the bus is shut off; this fault stays set until cleared.
    - The bus is also shut off when USB disconnects.
    - `walk`, `pattern` and `dir out` first check for control→data jumpers and refuse if they find any; `force` skips the check.
  - Design docs:
    - `docs/superpowers/specs/2026-11-25-bringup-firmware-design.md`
    - `docs/superpowers/plans/2026-11-26-bringup-firmware.md`
- **`zip` command (firmware 0.2, branch `zip-inquiry`):** works on the user's real drive (2026-12-28, 6 of 6 runs): a Z100P2, **PPA**, SCSI ID 6, `IOMEGA` / `ZIP 100` / `J.03`. Later Zip 100s use IMM, which `zip` can identify but not talk to.
  - Layers: `ppa_port` (PC register values to pins, the only place that translates), `ppa` (driver, reusable in the bridge), `imm_probe`, `zip` (command).
  - Spec: `docs/superpowers/specs/2026-12-28-zip-inquiry-design.md`. Hardware steps: `firmware/BRINGUP.md`, "Zip drive check".
  - With a drive attached, don't use `walk`, `pattern`, `scan`, `dir out` or `ctrl`.
- **`disk` and `read` commands (firmware 0.3, branch `disk-read`, on top of `zip-inquiry`):** disk size and one-block dump, read-only. Works on the real drive (2026-12-28) with a Mac-formatted Zip 100 disk: 196,608 blocks, repeat reads identical. `eject` and `disk` with no disk also work.
  - `disk.c` (SCSI commands over `ppa`, reusable in the bridge); the commands are in `zip.c`. `fake_zip` flags any command outside the read-only set plus eject. The drive's eject button is broken, so `eject` (firmware 0.4) is how the disk comes out.
  - Spec: `docs/superpowers/specs/2026-12-28-disk-read-design.md`. Hardware steps: `firmware/BRINGUP.md`, "Disk check".
- **`features` command (firmware 0.5, branch `features`, on top of `disk-read`):** 11 fixed queries about recovery features (health counters, retry settings, READ LONG and so on). Run on the real drive 12 times (2026-12-28). It supports READ LONG, READ BUFFER and defect lists, and says that replacement on read (ARRE), "return bad data" (TB), error correction (DCR) and retry counts can be changed.
  - `features.c`; `zip_session.h` is what the drive commands share. Spec with research, sources and results: `docs/superpowers/specs/2026-12-28-features-design.md`.
  - Zip drives replace weak blocks with spares **even while reading**, so read failing disks as little as possible.
  - Never send unknown opcodes to the drive: one could format the disk or damage the drive's firmware.
- **Rescue mode, step 1 (firmware 0.6, branch `rescue`, on top of `features`):** `rescue check` changes the read settings for the session (ARRE off, 3 retries), checks them and restores the originals. Works on the real drive (2026-12-28, 3 of 3 runs); a reset alone restores the settings.
  - `ppa.c` has a list of allowed commands (`allowed`, `allowed_out`) and refuses all others. Never add a write or format there for rescue work.
  - Spec with all four steps: `docs/superpowers/specs/2026-12-28-rescue-design.md`.
- **Rescue mode, step 2 (firmware 0.7, branch `imaging`, on top of `rescue`):** `rescue serve` plus `tools/zipimage.py` copy a disk to an image on the Mac, resumable, with a ddrescue map. Works on the real drive (2026-12-28): two copies of a healthy disk are identical, 84 KB/s, 20 minutes per disk.
  - A second disk has a bad spot in blocks 69504–69567 that gives sense 4/E1/00 (hardware error) and a click, although the drive is fine. The program stops at key 4; step 3 must handle this. Keep the disk for testing.
  - The Mac program is Python standard library only. Its tests (`tools/test_zipimage.py`, part of ctest) run it against `sim_board`: the real firmware code and `fake_zip` behind a pseudo-terminal.
- **Rescue mode, step 3 (firmware 0.8, branch `bad-blocks`, on top of `imaging`):** `zipimage.py` narrows bad spots down to single blocks, tells them from a failing drive by reading a good block after each failure, and stops after 10 failed reads per run. `--last-resort` uses the drive's own retries and keeps damaged data. On the real drive (2026-12-29) it got past the damaged area, checked the drive after each of 13 failed reads and copied 99.1% of the disk. **Not yet tried on the real drive:** narrowing down to single blocks, `--last-resort`.
  - The damage is in blocks 69504–71359, all in free space: the disk was erased and holds no files.
- **ZipScope, steps 1 and 2:** `tools/zipscope.html`, a one-file viewer for disk images and their ddrescue maps: block map, contents, hex, files (FAT12, FAT16, HFS, HFS+), and which files are damaged. No packages, no network. Reads both real test images like macOS does.
  - The healthy test disk is a reference disk: each sector holds its own address and a CRC-32. Never write to it.
  - Tests: `node --test tools/test_zipscope.js tools/test_zipscope_files.js` (also in ctest) and `node --test tools/test_zipscope_page.js` (headless Chrome, by hand).
  - Next: search for erased files; later the same page over Wi-Fi from a Pico 2 W (same pins; the Wi-Fi chip uses only GP23, 24, 25 and 29). Spec: `docs/superpowers/specs/2026-12-29-zipscope-design.md`.
- **ZipScope app:** `ZipScope.command` starts `tools/zipscope.py`, a local web server (127.0.0.1, random key in the address) that serves the page with a drive panel: check, copy with live map, pause, eject. Copies go to `~/Documents/Zip Disks`. It runs `zipimage.py --events` for the copy, in its own process. Passing with the simulated drive; **not yet tried on the real drive**.
  - Tests: `tools/test_zipscope_app.py` (in ctest) and the page test. To try it without hardware: `python3 tools/test_zipscope_app.py serve blocks=6000 bad=1500 bad_count=2`. Spec: `docs/superpowers/specs/2026-12-29-zipscope-app-design.md`.
- **Next:** rescue step 4 (READ LONG), later USB MSC (read-only first).

## Firmware plan (bridge, not started)
- PIO handles the parallel timing (nibble mode first, EPP later).
- TinyUSB MSC presents the device to the host; its SCSI commands are translated into PPA-wrapped SCSI to the drive.
- Port the PPA connect/select/handshake sequences from `ppa.c`.
- Expect roughly 100–500 KB/s.
- LEDs: blink READ/WRITE per transfer with a minimum on-time (about 30–50ms) so short transfers stay visible; READY on once the Zip answers, blinking for errors. PWR is hardware (+3V3).
- Debugging tip: a CZH-LABS D-1042 DB25 breakout inline between a real PC and the drive, plus a logic analyzer, captures known-good PPA traffic.
