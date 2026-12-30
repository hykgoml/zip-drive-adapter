# Rescue mode: image a failing Zip disk as gently as possible

Date: 2026-12-28. Status: design approved in conversation; steps 1 (branch rescue) and 2 (branch imaging) done and working on the real drive.

## Purpose

Copy as much as possible off a failing Zip 100 disk without making it worse. The [`features` results](2026-12-28-features-design.md#results-on-the-real-drive) say this drive can stop replacing weak blocks while reading, change its retry count, and return bad blocks with their errors.

Steps, each with its own tests, code review and hardware check:

1. **Settings.** Change the error recovery settings, check them, and learn whether a reset restores them. *(this step in detail below)*
2. **Imaging.** Binary transfer with checksums and a Mac program; image a healthy disk twice and compare. Measure speed.
3. **Bad blocks.** The passes below, tested on the simulated drive until a bad disk that can be spared is available.
4. **Raw reads.** READ LONG as a separate experiment.

## Rules for every step

- The disk's data is never written. The driver itself refuses every command that is not on its list, before anything reaches the drive.
- Settings are never saved: MODE SELECT always has SP = 0, and only page 01 is sent.
- Settings are read back after each change and after each reset, and the session stops if they are not what was asked for.
- Every session starts with a reset and ends by putting the original settings back.

## Outline of steps 2 and 3 (details when they start)

- The board sends blocks in chunks with a CRC-32; the Mac asks again if it doesn't match.
- A Python program saves the image and a map in the format of GNU ddrescue, and can resume.
- Passes: large chunks with few retries, skipping past trouble; then the gaps block by block; then more retries; last, bad blocks with "return bad data" (TB) on, always marked as damaged.
- It stops by itself when the drive can't read good areas any more, or when the spare counts drop.

## Step 3: bad blocks

Every failed read can make the drive click and may wear the heads, so the aim is few failed reads, and the most data before the first ones that matter. This replaces step 2's rules for unreadable chunks.

**After every failed read** (key 3 or 4) the program reads one block that was copied before and compares it with the image. The block is a different one each time, far from the failure and from the last check, because the drive may still have that in memory. The same data means a bad spot: it is marked, and the copy goes on. An error or different data means a failing drive: the program stops and marks nothing. If nothing far enough away has been copied, it reads up to two untried blocks, chosen at random, without comparing; one that works is enough.

The failed read is saved in the map before the check. If the program is stopped during the check, the next run does the check first and doesn't read the bad piece again.

**At most 10 failed reads per run** (`--max-errors N`). Then it stops; the same command goes on without repeating the failed reads. The user can listen to the drive and decide.

**Passes**, each finished before the next:

1. Untried areas in 64-block chunks. After a failure it jumps ahead: 1 chunk, then 2, 4 and so on up to 64 while failures continue. A failed chunk is marked `*`.
2. What was jumped over, in the same way but without jumping.
3. Trimming: each `*` area block by block, from the front to the first bad block, then from the back to the last one. What is between is marked `/`. For one bad block this costs one more failed read; halving would cost up to six.
4. Scraping: the `/` areas block by block. Bad blocks are marked `-`.
5. Only with `--last-resort`: each `-` block once more, with the drive's own number of retries (22) and "return bad data" (TB) on. If it reads without an error, it is good. If it comes with an error, the data goes into the image, but the block stays `-` and is listed in the map as damaged. Each block is tried once, over all runs.

**A read that ends the session twice** in the same place (the drive stops answering) counts as a failed read, if the drive works after the new start. The program waits 1, 2, then 4 s before a new start, and stops after 4 lost sessions in a row without progress.

At the end the image is extended to the disk's full size, and the bad blocks are listed. Exit status 1 as long as any block is bad.

Protocol version 2 (firmware 0.8) adds:

| Request | Answer |
|---|---|
| `h` | `H`; until the session ends the drive uses its own retry count and TB. ARRE stays off, error correction stays on |
| `r <block> 1` after `h` | also `B <block> 1 <crc32> <key> <asc> <ascq>` and 512 raw bytes: damaged data, for sense keys 3 and 4. Asked again, the board sends the same data without reading the disk |

Hardware check, with the expendable disk that has a bad spot at 69504 to 69567: resume its image and listen. Then `features`: spares and settings unchanged. READ LONG and TB are untested on this drive; TB may return nothing for key 4, because the drive never found the block.

## Step 2: `rescue serve [force]` and `tools/zipimage.py`

`rescue serve` starts like `rescue check`, keeps the gentle settings on, and answers requests from the Mac program until `q`, ESC, a disconnect or a fatal error. Then it restores the settings as in step 1. The console's `ok` or `error: ...` line ends the session.

| Request (one line) | Answer |
|---|---|
| (start) | `RESCUE 1 <blocks> 512` |
| `r <block> <count>`, count 1 to 64 | `D <block> <count> <crc32>` and then count x 512 raw bytes; or `E <key> <asc> <ascq>` (hex) if the drive reports a problem |
| `s` | `S <hex>`, the Iomega disk status page, or `S -` |
| `q` | the session ends |

- The Mac sends one request at a time. Any byte that arrives while the board is reading cancels the session.
- A link error or a unit attention (reset, disk changed) ends the session, because the settings may be lost. The Mac program starts a new one, but stops when two in a row end without progress.
- A chunk is read completely before anything is sent, so a failed read never sends partial data.
- The CRC-32 (as in zlib) covers the way from the board to the Mac only. Nothing protects the parallel link; two images are compared for that.

`zipimage.py IMAGE [--port PORT] [--map MAP]`, Python standard library only:

- Reads in 64-block chunks. A bad CRC or cut-off data is asked for again, at most 3 times. The board then sends the same data again without reading the disk.
- The map (default `IMAGE.map`) is a GNU ddrescue map file, written atomically at most every 5 s, after the image data has been flushed.
- Resuming: the map also holds a comment with the disk's serial number; another disk is refused. A disk without a usable serial number is resumed only with `--same-disk`. Comments also hold the image's file name and the spare sector counts, so spares used up between runs are noticed. An existing image without a map is never overwritten.
- If the program can't tell that the original settings are back, it says to turn the drive's power off and on.
- A chunk that can't be read (sense key 3 or 4) is marked non-trimmed (`*`) for step 3. The program stops after 10 such chunks, at once on a hardware error (key 4), at once and without marking anything on any other sense key, and when the number of spare sectors drops. It checks the spares every 16 MB.
- Ctrl-C saves the map and ends the session properly.
- Exit status: 0 complete, 1 incomplete, 2 could not start.

Tests: the board side in `test_rescue`; the program against `sim_board`, which is the real firmware code and the simulated drive behind a pseudo-terminal.

Result, 2026-12-28, firmware 0.7, Z100P2 J.03: pass with a healthy disk. Two complete copies (196,608 blocks, 1,198 s each, 84 KB/s) are identical, block 0 matches `read 0`, and the settings and spare counts are unchanged. Interrupting and resuming was tested on another disk.

That other disk has a bad spot in blocks 69504 to 69567: the drive answers 4/E1/00 (hardware error, code specific to Iomega, meaning unknown) with a click, twice in the same place. Block 69504 alone reads fine. The drive then copied the healthy disk without an error, so the fault is in the disk. **So key 4 can mean a bad spot, not only a broken drive.** Its defect list is about 1,900 bytes long; the healthy disk's is 176. It is a good test disk for step 3.

Step 3 on that disk, 2026-12-29: the damaged area is larger, blocks 69504 to 71359. Everything else was copied (99.1%). Details are in `firmware/BRINGUP.md`, "Bad spot check". Single blocks and `--last-resort` are still to be tried.

Hardware check: image a healthy disk twice; both files must be identical, block 0 must match `read 0`, and `features` must be unchanged. Note the speed.

## Step 1: `rescue check [force]`

Needs a disk. Starts like `disk`, then:

1. Read mode page 01 (current values) and keep it as the original.
2. Send it back with ARRE (byte 2 bit 6) cleared and read retries (byte 3) set to 3. Nothing else changes.
3. Read it again; bytes 2 to 7 must be exactly what was sent.
4. Read block 0, to show that reading works with these settings.
5. Reset the drive, wait until it is ready, read the page again.
6. If it is not the original, send the original and check that.

Output:

    Settings now:    swap weak blocks on, 22 read retries (C8 16)
    Rescue settings: swap weak blocks off, 3 read retries (88 03)
    Block 0: read OK
    After a reset:   original settings are back
    ok

If the reset does not restore them, the last line is `After a reset:   rescue settings remained; original settings sent back`.

After the settings were sent, every way out (error, key, USB disconnect) runs steps 5 and 6 first, not cancellable but limited to about 10 s. (A USB disconnect here means that the terminal closed. Pulling the cable cuts the Pico's power, so nothing is restored then.) If that fails: `error: could not confirm the original settings; turn the drive's power off and on`.

If swapping is already off at the start, the original settings are unknown and nothing is sent: `error: the rescue settings are already on; turn the drive's power off and on, then try again`. If the settings can't be read after the reset, the last line is `After a reset:   settings could not be read; original settings sent back`. After a bus fault, a line says that the drive may still have the rescue settings.

Other errors: `the drive did not take the settings (asked for 88 03, got C8 16)`, plus those of `disk`.

### MODE SELECT(6)

CDB `15 10 00 00 14 00` (PF = 1, SP = 0, 20 bytes). Data: header `00 00 00 08`, the 8-byte block descriptor for 512-byte blocks (MODE SENSE must have returned the same layout and block size), and the 8-byte page with its PS bit cleared. This is the form a published capture shows a Zip accepting for page 2F.

### Code

- **`ppa.c`**: `ppa_command_out` sends data in the phase `C0` (drive wants data), each byte with the same strobe as a command byte. If the drive wants more than there is, that is an unexpected phase; if it goes to status early, that status decides, but GOOD before all data was taken is an unexpected phase. New error `PPA_REFUSED`: `ppa_command` accepts only 00, 03, 06 (pages 1 and 2), 12, 1A, 1B (exactly the eject form), 25, 28, 37, 3C (descriptor only), 3E and 4D; `ppa_command_out` accepts only the CDB above, with the header, block descriptor and page header above and error correction left on (DCR = 0). The CDB length must fit the opcode.
- **`mode_page.c`**: the page search, moved from `features.c`.
- **`disk.c`**: `disk_get_recovery`, `disk_set_recovery`.
- **`rescue.c`**: the command.
- **`fake_zip`**: mode page 01 with changeable bits, data-out phase, options to ignore a change, keep it across a reset or refuse it. Records an error for a saved, malformed or not allowed MODE SELECT.

### Tests

Refused commands (WRITE 6/10/12, FORMAT, MODE SELECT with SP, WRITE BUFFER, REASSIGN, 0C, 0D and wrong lengths) cause no activity on the port. Exact bytes of the settings sent. Each error above, cancel and USB disconnect at different moments, link errors while sending; after each, the simulated drive has its original settings.

### Hardware check

Result, 2026-12-28, firmware 0.6, Z100P2 J.03: pass, 3 of 3 runs. The drive took `88 03`, read block 0 with it, and **a reset restored `C8 16` each time**. Everything else in `features` was unchanged, spare counts included.

With an expendable disk: `features`, `rescue check` three times, `features` (page 01 must read `C8 16` and the spare counts must not have changed), `read 0`.
