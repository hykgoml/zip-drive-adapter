# `zip` command: find the drive and read its ID

Date: 2026-12-28. Status: approved; implemented on branch zip-inquiry; works on the real drive.

## Purpose

Add one console command, `zip`, to the bring-up firmware. It finds a parallel Zip drive, sends SCSI INQUIRY and prints the drive's name. It is the first part of firmware piece 2 (PPA driver plus serial console) from the [bring-up spec](2026-11-25-bringup-firmware-design.md), and the first time the board talks to a real drive.

Target drive: Iomega Z100P2 (Zip 100, parallel). It is probably PPA; later Zip 100s use a different interface chip (IMM), so the command also identifies an IMM drive.

**Done when** `zip` prints the vendor, product and version of the user's real drive, or says that it is an IMM drive.

Out of scope: reading or writing disk blocks, any SCSI command except INQUIRY, talking SCSI to an IMM drive, byte (PS/2) and EPP modes, PIO, USB mass storage.

## Reference and licence

Protocol reference: Linux v6.12 `drivers/scsi/ppa.c`, `ppa.h`, `imm.c`, `imm.h` (GPL-2.0). Our code is written from the protocol facts below, not copied. Source comments name the reference.

## Connection

The board's J1 (female) plugs directly into the drive's male port marked "zip". The drive has its own 5V supply. No disk is needed. `walk`, `pattern`, `scan`, `dir out` and the `ctrl` command must not be used with the drive attached; `BRINGUP.md` will say so.

## Signal translation

The Linux code uses PC register values. A PC inverts some lines in hardware and this board does not. All sequences below use PC register values; two functions in `ppa_port.c` are the only place that translates.

**Control** register `c` to our pin levels (bit 0 = /STROBE, 1 = /AUTOFD, 2 = /INIT, 3 = /SELIN): `pins = (c ^ 0x0B) & 0x0F`.

| c | /STROBE | /AUTOFD | /INIT | /SELIN |
|---|---|---|---|---|
| 0x4 | 1 | 1 | 1 | 1 |
| 0x6 | 1 | 0 | 1 | 1 |
| 0x8 | 1 | 1 | 0 | 0 |
| 0xC | 1 | 1 | 1 | 0 |
| 0xD | 0 | 1 | 1 | 0 |
| 0xE | 1 | 0 | 1 | 0 |

**Status** register `r` from our pin levels: bit 7 = NOT BUSY, bit 6 = /ACK, bit 5 = PE, bit 4 = SELECT, bit 3 = /ERROR, bits 2–0 = 0. With nothing attached every pin reads 1, so `r` = 0x78.

## Bus rules

- The data direction is **out** for the whole conversation. Replies come over the status lines in nibble mode.
- The drive drives the data lines only when told to send bytes: `c` with bit 0 set and bit 3 clear (/STROBE = 0 and /SELIN = 1). The code must never put such a value on the pins **while the data direction is out**; `ppa_port_ctrl` treats one as a bus fault.
- The jumper check at the start of `zip` does pull /STROBE low alone, which is such a value, and it runs with the drive attached. That is safe: the data direction is still in, so nothing fights, and the control lines are back at rest before the direction goes out. If an earlier run was cut off mid-command (USB pulled), the drive may answer it on the data lines and cause a false jumper refusal; power-cycling the drive or `zip force` clears that.
- After every data or control write, wait 3 µs. The SDK's `busy_wait_us_32(n)` ends on the nth timer tick, so it only guarantees n−1 µs: a wait of 1 can be almost nothing, for example after a USB interrupt. 3 guarantees 2 µs. Longer delays are allowed by the protocol, so interrupts stay on.

## Sequences

`d(x)` writes data, `c(x)` writes control, `r` reads status.

**connect pulse** `cp(b)`: d(b) c(4) c(6) c(4) c(C). **connect**: cp(00) cp(3C) cp(20) cp(8F).

**disconnect pulse** `dp(b)`: d(b) c(C) c(E) c(C) c(4) c(C). **disconnect**: dp(00) dp(3C) dp(20) dp(0F).

**reset pulse**: d(40) c(8), wait 30 µs, c(C). It is always sent while connected.

**probe** (is a PPA chip there?): disconnect; connect; c(E), then `r` bit 3 must be 1; c(C), then `r` bit 3 must be 0. If both hold: reset pulse, wait 1 ms, disconnect, wait 1 ms: found. Otherwise: wait 1 ms, disconnect, wait 1 ms: not found, no reset.

**select(id)**: wait up to 5 ms for `r` bit 6 = 0; d(1 << id) c(E) c(C) d(80) c(8); wait up to 5 ms for `r` bit 6 = 1. Either timeout means the ID was not selected. Cancel is not polled inside select (it takes at most about 10 ms); it is checked before connect and right after select.

**wait ready(limit)**: poll about every 1 µs until `r & 0xC0 == 0xC0`; return `r & 0xF0`:

| Phase | Meaning |
|---|---|
| 0xC0 | drive wants data |
| 0xD0 | drive has data to send |
| 0xE0 | drive wants command bytes |
| 0xF0 | drive has status to send |

**byte out(b)**: d(b) c(E) c(C). **byte in**: c(4), high nibble = `r & 0xF0`; c(6), low nibble = `(r & 0xF0) >> 4`; c(C).

**command**:

1. connect; select(id); c(C).
2. For each command byte: wait ready (1 s for the first byte, 50 ms after that); the phase must have `phase & 0x50 == 0x40`; byte out.
3. Wait ready (1 s) before each data byte. Phase 0xD0: byte in and store it. Phase 0xF0: go to step 4. Any other phase is an error. More bytes than the buffer holds is an error.
4. byte in: the SCSI status byte. Then wait ready (50 ms); if the phase is 0xF0, byte in the message byte and discard it. A timeout here is not an error.
5. disconnect.

INQUIRY is `12 00 00 00 24 00`, reply buffer 36 bytes.

**How a command ends.** A selected drive holds the SCSI bus until it finishes a command or is reset; a disconnect only detaches the parallel-port chip. So:

- Select failed: disconnect.
- Success: disconnect.
- Any error or cancel after select succeeded: **recover** = disconnect, connect, reset pulse, wait 1 ms, disconnect, wait 1 ms.

The code never selects a drive without sending it a command.

**Finding the drive** is done with INQUIRY itself: run the command for each ID in the order 6, 0, 1, 2, 3, 4, 5 (7 is the host). `PPA_NO_TARGET` means try the next ID; any other result ends the search. If no ID answers, wait 250 ms (cancellable) and try the list again, up to 3 rounds, since the probe just reset the drive.

The whole command ends in `bus_safe()`.

## IMM check

Only run when the PPA probe finds nothing. It never selects a drive or sends SCSI.

**cpp(b)**: c(C) 2 µs; d(AA) 10 µs; d(55) 10 µs; d(00) 10 µs; d(FF) 10 µs; s1 = `r & 0xB8`; d(87) 10 µs; s2 = `r & 0xB8`; d(78) 10 µs; s3 = `r & 0x38`; d(b) 2 µs; c(C) 10 µs; c(D) 2 µs; c(C) 10 µs; d(FF) 10 µs.

It answers "connected" for s1/s2/s3 = B8/18/30, "disconnected" for B8/18/38, otherwise "no device".

**probe**: cpp(E0), cpp(30), then cpp(E0) must answer "connected" for an IMM drive. Always finish with cpp(30), which deselects.

## Modules

| File | Job | Depends on |
|---|---|---|
| `ppa_port.h/.c` | PC register values to and from pins; the settle time; the forbidden-value check | `bus` |
| `ppa.h/.c` | probe, command, recover. No printing, no INQUIRY knowledge | `ppa_port` |
| `imm_probe.h/.c` | the IMM check | `ppa_port` |
| `zip.h/.c` | the console command: jumper check, order of steps, INQUIRY decoding, messages | `ppa`, `imm_probe`, `scan`, `console`, `leds`, `bus`, `io` |

`bus` gains one function, `bus_fault(why)`, so `ppa_port` can raise a fault through the existing sticky mechanism.

```c
typedef enum { PPA_OK, PPA_NOT_FOUND, PPA_NO_TARGET, PPA_TIMEOUT, PPA_BAD_PHASE,
               PPA_OVERRUN, PPA_CANCELLED, PPA_FAULT } ppa_err_t;

typedef bool (*ppa_cancel_fn)(void);     /* polled at least every 10 ms while waiting */
void ppa_set_cancel(ppa_cancel_fn fn);   /* NULL = never */

/* All need the data direction out and U1/U2/U3 on. All leave the drive disconnected. */
ppa_err_t ppa_probe(void);
ppa_err_t ppa_command(uint8_t id, const uint8_t *cdb, size_t cdb_len,
                      uint8_t *in, size_t cap, size_t *got, uint8_t *scsi_status);

const char *ppa_last_step(void);         /* "probe", "select", "command", "data", "status" */
uint8_t ppa_last_status(void);           /* last r seen before the error's disconnect */
```

`ppa_command` returns `PPA_NO_TARGET` if select fails. The search over IDs and rounds is in `zip.c`.

## The command

`zip [force]`, marked as changing pins, so it is refused while faulted.

1. `bus_safe()`, U1 on, then the same control→data jumper check as `walk`. `force` skips it. The refusal hint changes from naming `walk` and `pattern` to "or add 'force' if none are fitted" (update the comment in `scan.h` and the assertion in `test_exercise.c`). Then the data direction goes out with d = 0.
2. c(C), then `ppa_probe`. If not found, the IMM check.
3. Find the drive with INQUIRY, as above.
4. Print the result; `bus_safe()` on every path.

Any key, or USB disconnecting, cancels. READ flashes when INQUIRY data arrives.

**Output on success:**

```
PPA interface: found
Drive: SCSI ID 6
Vendor: IOMEGA   Product: ZIP 100   Version: D.09
ok
```

Vendor is reply bytes 8–15, product 16–31, version 32–35. Trailing spaces are trimmed; bytes outside 0x20–0x7E print as `.`.

**Errors** (printed by the console as `error: ...`):

| Case | Message |
|---|---|
| No PPA, no IMM | `no drive answered; check its power and that it is in the port marked "zip" (status 0x78)` |
| IMM answered | `newer IMM drive found; this firmware can't talk to it yet` |
| PPA, no ID selected | `PPA interface found, but no drive selected (status 0x..)` |
| Timeout, bad phase, overrun | `stopped at <step>: <timeout / unexpected phase / too much data>, status 0x..` |
| SCSI status not 0 | `drive refused INQUIRY (SCSI status 0x..)` |
| Fewer than 36 bytes | `short reply: <n> of 36 bytes` |
| Key pressed | `cancelled` |

The SCSI status is masked with 0x3E before it is judged. A bus fault is reported by the existing fault path.

The firmware version becomes 0.2. `help` lists the command.

## Testing

Mac tests, run with ctest under ASan/UBSan like the existing suites.

**`fake_zip`**: a simulated drive on the fake board's cable. It watches pin levels, not register values, so an error in the translation functions shows up as a failed test. It has a PPA mode and an IMM mode (IMM answers only the check), and can be told to stop answering at a chosen point. It records an error if the forbidden control value is on the pins while U1 is enabled with its direction out, if the board sends a data or command byte while the drive is not asking for one, or if data or control lines change again less than 1 guaranteed µs after the last change. Once selected it keeps `r` bit 6 = 1, even across a disconnect, until the command completes or a reset pulse arrives. Tests clear the "stop answering" setting themselves before running a second command.

It runs from the single `fake_on_op` hook, which fires on writes and delays but not on reads, and sets status levels with `fake_stuck`. Tests that need the hook too must chain to it.

| Suite | Covers |
|---|---|
| `ppa_port` | every control value in the table above; all 32 status patterns against a hand-written table; a forbidden value faults the bus |
| `ppa` | probe with and without a drive; no target at an ID; INQUIRY byte for byte; two commands in a row; timeout at select, command, data and status; wrong phase; too much data; missing message byte is accepted; cancel during a wait; after each failure past select, a second command succeeds |
| `imm_probe` | IMM found; no device; a PPA drive is not reported as IMM |
| `zip` | each output and error in the tables; drive at ID 6 and at another ID; found on the second round; `zip` again after a cancel mid-command; unprintable bytes; jumper refusal and `force`; every path ends in the safe idle state |

After every test the bus must be in the `bus_safe` state (or faulted, where that is the point), and `fake_fights` must be 0. `fake_fights` only sees conflicts on the Pico side of the buffers; the `fake_zip` forbidden-value check is what covers board against drive. Tests of the 1 s timeouts may overflow the fake's call log, so they don't check `fake_log_overflow`.

The simulation only checks our reading of the protocol. **The real drive is the acceptance test.**

## Hardware check

Added to `BRINGUP.md` as a new section:

1. Board alone, nothing attached: `zip` reports that no drive answered, with status 0x78.
2. USB unplugged and drive unpowered: plug J1 into the port marked "zip", supporting the board. If the hex posts stop it seating, remove J1's.
3. Power the drive, then plug in USB. Run `status`, then `zip`.
4. Expect the drive's name. Run it five times; every run must match.
5. If it fails, note the message and status. The D-1042 breakout with all its caps on can go in between for a logic analyzer capture.
