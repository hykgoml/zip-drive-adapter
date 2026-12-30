# Bring-up checklist (board v0.6)

## Results: first v0.6 board, 2026-12-28

| Step | Result |
|---|---|
| 1 PWR LED, 2 serial port, 3 `info` | Pass |
| 4 `leds` | Command ran. PWR and READY seen lit; READ and WRITE not yet confirmed by eye |
| 5 `status`, 6 `ctrl strobe` | Pass |
| 7 `walk` | Pass, by multimeter |
| 8 `pattern` | **Not run** (needs the logic analyzer) |
| 9 `scan`, no jumpers | Pass: 0 links, 0 possible shorts. D0–D7 all read `stuck low` |
| 10 loopback A, B, C (as C1 + C2), D | Pass: every expected link, 0 possible shorts, each scan run twice |

No board faults found.

## Checklist

Do these in order. Stop at the first failure; the "if not" column says where to look.

Tools: USB cable, serial terminal (`screen /dev/cu.usbmodem* 115200`, or any terminal), multimeter, logic analyzer, DB25 breakout with female-to-female jumper wires.

## 0. Build and flash

```bash
cmake -S firmware -B firmware/build -G Ninja && ninja -C firmware/build
```

Hold BOOTSEL, plug in USB, and copy `firmware/build/zipbridge_bringup.uf2` to the `RP2350` drive. The Pico reboots by itself.

Or, with the board in BOOTSEL mode and `picotool` installed:

```bash
picotool load -x firmware/build/zipbridge_bringup.uf2
```

## Steps

| # | Do | Expect | If not |
|---|---|---|---|
| 1 | Look the board over: chip orientation in the sockets, solder bridges. Plug in USB with nothing on the DB25. | PWR LED on. | 3V3 short or LED/R16 wrong way round. Unplug at once if anything gets hot. |
| 2 | Open the serial port. | READY blinks at 1 Hz before the port opens, then stays on. The banner and `>` prompt appear. Close and reopen the terminal: the banner and prompt come back. | No serial device: UF2 not flashed, or bad USB cable. |
| 3 | `info` | Version, chip, `oe data=off ctrl=on, dir=in`, all control lines `=1`. | — |
| 4 | `leds` | READY, then READ, then WRITE, each on alone for 0.5 s. | LED fitted backwards, or wrong resistor. |
| 5 | `status` with nothing connected | `/ACK=1 BUSY=1 PE=1 SELECT=1 /ERROR=1` | A 0 points at that line's 10k pull-up (R9–R13) or U3. |
| 6 | `ctrl strobe 0`, `status`, `ctrl strobe 1` | READ and WRITE flash. No change in status (nothing is wired yet). | — |
| 7 | No jumpers. Multimeter between DB25 pin 18 (GND) and the pin named. Run `walk 3000` and press Enter. | Each named pin reads about 3.3 V while it's high, and every other output pin reads about 0 V. | A pin stuck low or high: U1/U2 solder, or its 100Ω resistor (data only). A pin that is high at the wrong step: swapped traces. Refused with no jumpers fitted: crosstalk; run `scan` (step 9) to see it, then use `walk force`. |
| 8 | No jumpers. Logic analyzer on pins 2–9, 1, 14, 16, 17 (GND on 18). Run `pattern`, press Enter, and capture 50 ms. | D0 12 kHz, D1 6, D2 4, D3 3, D4 2.4, D5 2, D6 1.71, D7 1.5, /STROBE 1.33, /AUTOFD 1.2, /INIT 1.09, /SELIN 1.0 kHz. Clean edges. | A missing line points at its buffer pin. Two lines that look the same point at a bridge between them. Refused with no jumpers fitted: crosstalk; run `scan` (step 9) to see it, then use `pattern force`. |
| 9 | No jumpers. `scan` | `scan: 0 links, 0 possible shorts, ...`. The 5 status pins read `stuck high`; the data lines read `floating?` or `stuck`. | Any link here means crosstalk (see below). Treat later results with care. |
| 10 | Loopback passes A–D below, with `scan`. | The output listed for each pass. | See "Reading scan output". |

Notes:

- Step 7: WRITE flashes for 30 ms at each `walk` step. Step 8: during `pattern` WRITE looks steadily lit.
- Step 8: edges have a few µs of jitter from USB interrupts, but the average frequency is exact. D0 can very rarely miss one pulse (a stretched half-period). Neither is a wiring fault.
- The data pins have pull-ups (RP2350 erratum E9). With `oe data off`, `data` reads `0xFF`. That is normal.
- Step 9: an unwired data line can pick up a neighbouring control line through crosstalk and show a false link. If this scan shows any link, crosstalk is present.

The terminal must raise DTR (`screen` does). Otherwise `walk` and `pattern` cancel at once and no output is shown.

Console: `help scan` shows the jumper rules. Ctrl-U or Ctrl-C clears the line. Keys typed during `leds` run after it finishes.

## Jumper rules (scan)

- Wire an **output to an input** only: data → status, control → status, or control → data.
- **Never** join two control pins, or two data pins.
- **At most one jumper per input pin.**
- **Remove all jumpers** before `walk`, `pattern` and `dir out`; the firmware refuses if it detects control → data jumpers, but it can't see data↔data or control↔control ones.

The scan can't see every wiring mistake (see "Blind spots"), so check the jumpers by eye.

## Loopback passes

Pins are DB25 pin numbers. Each "x→y" is one jumper on the breakout. Unplug USB before moving jumpers.

With the CZH-LABS D-1042 breakout:

- Pull off all the black caps first. They only link each pin straight through (MALE n to FEMALE n), so with just the caps fitted `scan` finds no links.
- Use female-to-female jumper wires on the **MALE** (left) header pin of each row: that is the connector plugged into the board.
- Each header pin takes one wire, so split pass C in two: **C1** = 16→10, 17→11, 1→2, 14→3 and **C2** = 16→4, 17→5. Between them they should show all six pass C links.

Wiring maps: [pass A](../images/loopback_wiring_pass_A.png), [passes B, C1, C2 and D](../images/loopback_wiring_pass_B_C_D.png).

### Pass A: 2→10, 3→11, 4→12, 5→13, 6→15

```
D0 (pin 2) -> /ACK (pin 10)
D1 (pin 3) -> BUSY (pin 11)
D2 (pin 4) -> PE (pin 12)
D3 (pin 5) -> SELECT (pin 13)
D4 (pin 6) -> /ERROR (pin 15)
D0 (pin 2) stuck high
D1 (pin 3) stuck high
D2 (pin 4) stuck high
D3 (pin 5) stuck high
D4 (pin 6) stuck high
D5 (pin 7) floating?
D6 (pin 8) floating?
D7 (pin 9) floating?
scan: 5 links, 0 possible shorts, 5 stuck
```

D0–D4 read "stuck high" in phase 1 because they are wired to a status pin's 10k pull-up. That is expected.

### Pass B: 7→10, 8→11, 9→12, 1→13, 14→15

```
D5 (pin 7) -> /ACK (pin 10)
D6 (pin 8) -> BUSY (pin 11)
D7 (pin 9) -> PE (pin 12)
/STROBE (pin 1) -> SELECT (pin 13)
/AUTOFD (pin 14) -> /ERROR (pin 15)
D0 (pin 2) floating?
D1 (pin 3) floating?
D2 (pin 4) floating?
D3 (pin 5) floating?
D4 (pin 6) floating?
D5 (pin 7) stuck high
D6 (pin 8) stuck high
D7 (pin 9) stuck high
scan: 5 links, 0 possible shorts, 3 stuck
```

### Pass C: 16→10, 17→11, 1→2, 14→3, 16→4, 17→5

Pin 16 and pin 17 each carry two jumpers. That's fine: each is one output feeding two inputs.

```
/STROBE (pin 1) -> D0 (pin 2)
/AUTOFD (pin 14) -> D1 (pin 3)
/INIT (pin 16) -> D2 (pin 4)
/INIT (pin 16) -> /ACK (pin 10)
/SELIN (pin 17) -> D3 (pin 5)
/SELIN (pin 17) -> BUSY (pin 11)
D4 (pin 6) floating?
D5 (pin 7) floating?
D6 (pin 8) floating?
D7 (pin 9) floating?
PE (pin 12) stuck high
SELECT (pin 13) stuck high
/ERROR (pin 15) stuck high
phase 2 skipped: control -> data jumpers present
scan: 6 links, 0 possible shorts, 3 stuck
```

### Pass D: 1→6, 14→7, 16→8, 17→9

```
/STROBE (pin 1) -> D4 (pin 6)
/AUTOFD (pin 14) -> D5 (pin 7)
/INIT (pin 16) -> D6 (pin 8)
/SELIN (pin 17) -> D7 (pin 9)
D0 (pin 2) floating?
D1 (pin 3) floating?
D2 (pin 4) floating?
D3 (pin 5) floating?
/ACK (pin 10) stuck high
BUSY (pin 11) stuck high
PE (pin 12) stuck high
SELECT (pin 13) stuck high
/ERROR (pin 15) stuck high
phase 2 skipped: control -> data jumpers present
scan: 4 links, 0 possible shorts, 5 stuck
```

Each scan output starts with the jumper rules. The **unwired data lines** (the `floating?` lines) may instead show `stuck low` or `stuck high`, which raises the "stuck" count in the summary. Everything else should match exactly.

## Zip drive check (`zip`)

Result, 2026-12-28, firmware 0.2, Z100P2 plugged directly into J1: pass, 6 of 6 runs identical (`IOMEGA`, `ZIP 100`, `J.03`, SCSI ID 6).

`zip` finds the drive and reads its ID. It never touches a disk, and no disk is needed.

**With the drive attached, use only `zip`, `disk`, `read`, `eject`, `features`, `rescue`, `info`, `status` and `leds`.** `walk`, `pattern`, `scan`, `dir out` and `ctrl` toggle the lines without following the drive's protocol.

1. Remove all jumpers and unplug the breakout. With nothing attached, `zip` says `error: no drive answered; ... (status 0x78)`.
2. Unplug USB and the drive's power. Plug J1 into the drive's port marked "zip" (the one with pins) and support the board. If the hex posts stop it seating, remove J1's.
3. Power the drive, then plug in USB. Run `status`, then `zip`. Expect:

```
PPA interface: found
Drive: SCSI ID 6
Vendor: IOMEGA   Product: ZIP 100   Version: D.09
ok
```

(The version may differ.) Run it five times; every run must match.

| Message | Look at |
|---|---|
| `no drive answered` | Drive power, the right port, J1 fully seated |
| `newer IMM drive found` | The drive needs the IMM protocol, which this firmware doesn't have yet |
| `PPA interface found, but no drive selected` | Power-cycle the drive and try again |
| `stopped at <step>: ..., status 0x..` | Note the whole line. The breakout with all its caps on can go in between for a logic analyzer |
| `control -> data link seen` | A jumper is still fitted. If none is, power-cycle the drive, or use `zip force` |

## Disk check (`disk`, `read`)

Result, 2026-12-28, firmware 0.3, Z100P2, Mac-formatted Zip 100 disk: steps 1–3 pass. 196,608 blocks; `read 0` identical 5 of 5 times; the size in the disk's own block 0 and its partition map agree with the drive. Step 4 passes too, with `eject` (firmware 0.4).

Both commands are read-only: the firmware has no write or format command. `eject` ejects the disk. The drive itself may still move weak blocks to its spare area while reading, so on a failing disk read as little as possible. Use a **Zip 100** disk (a Zip 100 drive ejects 250MB disks at once).

1. With `zip` working, insert the disk and run `disk`. Expect `Size: 196608 blocks of 512 bytes (100 MB)`.
2. Run `read 0` five times. Every dump must match. A PC-formatted disk has `55 AA` as the last two bytes; a Mac-formatted one starts with `45 52` (`ER`).
3. `read 196607` prints the last block; `read 196608` is refused.
4. Eject the disk (`eject`, or the button on the drive) and run `disk`. Expect `error: no disk in the drive`.

| Message | Look at |
|---|---|
| `the two reads differ` | The connection between J1 and the drive |
| `drive reports a disk read error` | The disk: try another block, then another disk |
| `drive reports ... (sense k/aa/qq)` | Note the whole line |

## What the drive supports (`features`)

Result, 2026-12-28, firmware 0.5, Z100P2 J.03: pass, 12 runs. Answers are in the [spec](../docs/superpowers/specs/2026-12-28-features-design.md#results-on-the-real-drive). The defect list length varies between runs on this drive; everything else is identical.

`features` sends 11 fixed queries that may matter for data recovery and prints the answers: health counters, retry settings, defect lists, raw reads. It writes nothing and changes no setting.

1. Use a Zip 100 disk whose contents don't matter. Run `zip`, then `disk`.
2. Run `features` twice. Both runs must give the same answers (except the defect list length), and the bad sector counts must not grow.
3. Run `disk` and `read 0` again; both must still work.

`not supported` and `no such page` are normal answers. If the command stops with an error, note the whole output.

## Rescue settings check (`rescue check`)

Result, 2026-12-28, firmware 0.6, Z100P2 J.03: pass, 3 of 3 runs; a reset restores the original settings.

`rescue check` turns off the drive's replacing of weak blocks, sets 3 read retries, reads block 0, then resets the drive and makes sure that the original settings are back. Nothing is saved in the drive and nothing is written to the disk.

1. Use a Zip 100 disk whose contents don't matter. Run `features`.
2. Run `rescue check` three times. Expect `original settings are back` (or `original settings sent back`) each time.
3. Run `features` again: the error recovery settings must be `C8 16` again and the spare counts unchanged. Then `read 0`.

If it says `could not confirm the original settings` or `already on`, or if USB was unplugged while it ran, turn the drive's power off and on.

## Reading scan output

| Line | Means |
|---|---|
| `X (pin a) -> Y (pin b)` | A jumper from a to b works. |
| A link from the table missing | Bad jumper contact, or the signal path for X or Y: buffer, series resistor, solder. |
| `possible short: A / B -> Y` | Two or more outputs reach the same input (status or data), even when each reads as a clean link. Check the jumpers, then look for a solder bridge. |
| `weak or intermittent: A -> Y?` | The link follows only some of the time: loose jumper, or a cracked joint. |
| `stuck low` on a status pin | The pin is shorted to GND, or U3 or the line's pull-up is faulty. |
| `FAULT: <reason>. All buffers off; unplug to reset.` | Firmware hit an internal error. Report the reason. If it happened during a command, a second line follows: `error: fault (<reason>); unplug to reset`. |
| `scan aborted (partial)` | A fault stopped the scan. The links found so far are listed first, then the FAULT lines. No summary. |

### Blind spots

- Two outputs on one input whose fight reads as 1 look like an unwired input (`stuck high`).
- A control output and a data output on one status pin show as a single link from the control output (it wins).

## Disk copy check (`tools/zipimage.py`)

Result, 2026-12-28, firmware 0.7, Z100P2 J.03: pass with a healthy disk. Two complete copies (196,608 blocks, 1,198 s each, 84 KB/s) are identical, block 0 matches `read 0`, and the settings and spare counts are unchanged. Interrupting and resuming was tested on another disk.

That other disk has a bad spot in blocks 69504 to 69567: the drive answers 4/E1/00 (hardware error, code specific to Iomega, meaning unknown) with a click, twice in the same place. Block 69504 alone reads fine. The drive then copied the healthy disk without an error, so the fault is in the disk. **So key 4 can mean a bad spot, not only a broken drive.** Its defect list is about 1,900 bytes long; the healthy disk's is 176. It is a good test disk for step 3.

Needs firmware 0.7 and a healthy, expendable disk. Close any serial terminal first; only one program can use the port.

1. `features` and `read 0` on the console. Keep the output.
2. `python3 tools/zipimage.py a.img`. Note the speed. Press Ctrl-C once partway, then run the same command again: it must go on where it stopped.
3. `python3 tools/zipimage.py b.img`, without interrupting.
4. `cmp a.img b.img` prints nothing, and both SHA-256 values are the same.
5. The first 512 bytes of `a.img` (`xxd -l 512 a.img`) match `read 0`.
6. `features` again: the settings (`C8 16`) and the spare sector counts are unchanged.

Also check that `# zip serial:` in `a.img.map` is not blank; otherwise the program can't recognize the disk.

If the program says the drive may still have the rescue settings, turn the drive's power off and on.

## App check (`ZipScope.command`, firmware 0.8)

Needs a healthy disk, or one whose copy is not finished. Close any serial terminal first.

1. Double-click `ZipScope.command`. The browser opens the page; the panel says to put a disk in.
2. **Check drive.** It names the size (100.7 MB) and the spare sectors, and finds the copy if there is one.
3. **Copy this disk** or **Continue the copy.** The map fills in. Let it run for a minute, then **Pause**: it stops within a few seconds, without a click.
4. **Continue** to the end. Then **Eject**: the disk comes out.
5. **Quit.** (Closing only the browser page leaves the app, and a copy, running; closing the Terminal window pauses the copy.) On the serial console, `features` shows the settings `C8 16`.

## Bad spot check (`tools/zipimage.py`, firmware 0.8)

Needs an expendable disk with a bad spot, and someone who listens to the drive. One click per failed read is expected. **Repeated clicking without a failed read on screen: turn the drive off.**

1. `features`. Keep the output.
2. `python3 tools/zipimage.py bad.img --max-errors 3`, or the same with the image from an earlier, stopped copy. It should say `could not be read`, go on elsewhere, and stop after three failed reads.
3. If the drive sounds normal, run it again (without `--max-errors` for up to 10 failed reads) until it no longer says `run the same command again`. It lists the bad blocks.
4. `features` again: settings (`C8 16`) and spare counts unchanged.
5. `python3 tools/zipimage.py bad.img --last-resort` tries each bad block once more. Note which sense codes come, and whether any damaged data is saved.

If it says that the drive may be failing, stop and don't put in other disks.

Result, 2026-12-29, firmware 0.8, Z100P2 J.03: steps 1, 2 and 4 pass; step 3 not finished. The disk is the one whose copy stopped at 35.4% before.

| Run | Limit | Failed reads | Result |
|---|---|---|---|
| 1 | 3 | 3 | stopped as it should |
| 2 | 10 | 10 | after 4 failures it was past the damage and copied to the end of the disk at 83 KB/s, then went back to the parts it had skipped |

- 99.1% copied. All damage is in blocks 69504 to 71359: 896 blocks failed (in chunks), 832 not tried, 128 fine.
- Sense codes: 4/E1/00 nine times, 3/11/80 twice, 3/11/00 and 3/16/00 once each. The last three kinds are standard codes for unreadable data, which fits damage on the disk.
- The drive returned the right data in the check after every failure. Settings and spares (126 and 126) unchanged.
- Going on would cost up to 1,728 failed reads. The area is in free space, so there is no file to save.
