# `disk` and `read` commands: read blocks from a Zip disk

Date: 2026-12-28. Status: design approved in conversation; implemented on branch disk-read; reads a real disk.

## Purpose

Two read-only console commands on top of the working `zip` command ([spec](2026-12-28-zip-inquiry-design.md)). They prove that data on a disk can be read correctly, before any USB mass-storage work.

**Done when**, on the user's real drive, `disk` reports 196,608 blocks of 512 bytes for a Zip 100 disk and `read 0` prints the same block every time.

Out of scope: writing, formatting, ejecting, starting or stopping the motor, reading several blocks at once, speed, USB mass storage.

**Added later (firmware 0.4):** `eject [force]`, at the user's request because the drive's button is broken. It sends START STOP UNIT (`1B 00 00 00 02 00`), retrying while the disk is not ready, then polls for up to 5 s until the drive reports no medium.

**Read-only guarantee:** apart from that, the firmware sends only TEST UNIT READY (00), REQUEST SENSE (03), INQUIRY (12), READ CAPACITY (25) and READ(10) (28). The simulated drive records an error for any other command.

## Commands

Both take an optional `force`, which skips the jumper check as in `zip`. Both start like `zip` (jumper check, probe with reset, INQUIRY to find the ID) without printing its lines, then wait for the disk. Any key or a USB disconnect cancels. Every path ends in `bus_safe()`.

`disk [force]`:

    Disk: ready
    Size: 196608 blocks of 512 bytes (100 MB)

`read <block> [force]`, block in decimal: reads the size, refuses a block past the end, reads the block twice and compares. Then:

    Block 0 of 196608
    0000  EB 3C 90 ...  .<.
    ...
    01F0  ...
    both reads match

The dump is 32 lines of 16 bytes: offset, hex, text (`.` for unprintable bytes). Nothing is dumped if the reads differ. The second read may come from the drive's buffer, so this checks the cable link, not the disk surface.

## Waiting for the disk

TEST UNIT READY every 250 ms, for up to 15 s:

| Answer | Action |
|---|---|
| good | go on |
| sense key 6 (unit attention: just reset, or disk changed) | try again |
| sense 2/04/01 (becoming ready) | print `waiting for the disk to spin up` once, try again |
| SCSI status 08 (busy) | try again |
| sense 2/3A (no medium) | `no disk in the drive` |
| any other sense | `drive reports <text> (sense k/aa/qq)` |

After CHECK CONDITION (status 02), REQUEST SENSE follows at once. Key = byte 2 & 0F, ASC = byte 12, ASCQ = byte 13.

## Errors

- `no disk in the drive`
- `the disk is still spinning up; try again`
- `drive reports <text> (sense k/aa/qq)`, where the text names the sense key: `not ready`, `a disk read error` (3), `a drive hardware error` (4), `an invalid request` (5), `a reset or disk change` (6), otherwise `an error`
- `SCSI status 0x..`
- `short reply: <n> of <m> bytes`
- `block <n> is past the end (last block is <m>)`
- `unsupported block size: <n> bytes` (`read` only)
- `the two reads differ, first at byte <n>; check the connection`
- link errors as in `zip`; a drive that no longer selects is `stopped at select: no answer, status 0x..`

## Code

- **`ppa_command`** gains `timeout_ms`: how long to wait for the first data or status byte, and for each later data byte. INQUIRY and REQUEST SENSE use 1 s, the others 10 s. Waits are measured with the clock, not by counting polls, so a 10 s limit really is 10 s.
- **`disk.c`** (new, reusable by the bridge, no printing): `disk_test_ready`, `disk_capacity`, `disk_read_block`. Each sends one command, fetches the sense data if asked to, and returns a result with the link error, SCSI status and sense.
- **`zip.c`**: the start of `zip` becomes shared; holds the two new commands, the waiting and the messages.
- **`fake_zip`** gets a disk: present or not, spin-up time, unit attention after reset, sense for a failing read, a slow read, a corrupted read, and command lengths by SCSI group.

## Tests

`ppa`: a reply slower than the limit times out and one inside it succeeds. `disk`: each result, the exact command bytes, block numbers above 65535. `zip`: output and every error above, cancel while waiting and mid-read, and a working command afterwards. After each test the bus is safe and the simulated drive reports no protocol errors.

## Hardware check

With the disk in: `disk`, then `read 0` five times (must match), `read 196607` (last block), `read 196608` (refused). Then without a disk: `disk` says there is none.
