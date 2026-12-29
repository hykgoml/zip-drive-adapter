# `features` command: what can this drive do for data recovery?

Date: 2026-12-28. Status: approved; implemented on branch features; run on the real drive (see Results).

## Purpose

One console command that asks the drive which recovery-related commands and settings it supports, shows the disk's health counters, and prints the raw replies so they can be studied. It sends only queries from a fixed list.

**Done when**, on the user's Z100P2 (firmware J.03), every query in the list gives a clear answer (reply, "not supported" or "refused") and `zip`, `disk` and `read 0` still work afterwards.

Out of scope: trying unknown commands, changing any drive setting, recovery itself.

## What the research found

- **Health counters.** Iomega's command 06 page 2 returns, for each side, the spare sectors left and the bad sectors replaced. The published layout fits its published example (117 spare + 9 bad = 126), and 126 is the full pool per side according to GRC. Command 06 page 1 holds format and defect data; its layout is not published. [1][2]
- **Retry settings.** Iomega's mode page 2F holds the maximum read retries (0-15, default 15), "fault tolerant mode", "head cleaning on error" and the spin-down and park timers. [1]
- **Reading is not harmless on a weak disk.** The drive replaces weak sectors with spares during reads and SCSI VERIFY too. GRC saw read scans and verifies use up spares, on disks that were already in trouble. When the pool is empty, no more replacements are possible. [2][3]
- **A bad drive can make a good disk look bad.** GRC recovered a disk with no spares left by reading it with many retries and rewriting it on a healthy drive. [2]
- **The drive ends some commands early.** Another Z100P2 (IMM, firmware P.04) goes to the status phase before it has taken the whole command when it dislikes a field. Our driver would call that "unexpected phase" and reset the drive. [4]
- **Not documented anywhere we found:** READ LONG, READ BUFFER and mode page 01 on a Zip. Commands 0C (passwords and protection) and 0D (unknown) exist, and we stay away from them.

Sources: [1] philpem.me.uk, "Iomega Zip and Jaz drive notes". [2] grc.com, `iomegar&d.pdf`. [3] grc.com, `codknowledge.htm`. [4] Linux patch "scsi: devinfo: Add BLIST_SKIP_IO_HINTS for Iomega ZIP", 2026-02-27. These are other people's findings, mostly on other Zip models, so every reply is checked before it is interpreted.

## Queries

The complete list, constant in the source:

| Query | CDB | Tells us |
|---|---|---|
| Iomega disk status | `06 00 02 00 3F 00` | Spares, bad sectors, protection |
| Iomega format status | `06 00 01 00 40 00` | Raw only |
| Error recovery settings, current | `1A 00 01 00 40 00` | Retries, automatic replacement on read (ARRE), "return data even if bad" (TB) |
| Same, changeable | `1A 00 41 00 40 00` | Which of those can be changed |
| Iomega settings, current | `1A 00 2F 00 40 00` | Maximum read retries, flags |
| Same, changeable | `1A 00 6F 00 40 00` | Which of those can be changed |
| All settings pages | `1A 00 3F 00 FF 00` | Anything else |
| Defect list header | `37 00 1D 00 00 00 00 00 04 00` | Defect lists readable? |
| Drive memory size | `3C 03 00 00 00 00 00 00 04 00` | READ BUFFER descriptor only |
| Log page list | `4D 00 40 00 00 00 00 00 40 00` | Any error logs? |
| Read block 0 with ECC, length 0 | `3E 00 00 00 00 00 00 00 00 00` | READ LONG known? No data moves |

None of these writes, and none takes data from us. Never sent: MODE SELECT, WRITE BUFFER, FORMAT UNIT, SEND DIAGNOSTIC, REASSIGN BLOCKS, VERIFY, WRITE LONG, 0C, 0D, or any opcode not in the list.

## Behaviour

`features [force]` starts like `disk` and needs a disk. Each query runs once, in order:

    Iomega disk status: 63 bytes
      0000  02 3D 00 02 ...
      spare sectors left: side 0 117 of 126, side 1 126 of 126
      bad sectors replaced: side 0 9, side 1 0
    Drive memory size: not supported
    Read with ECC: supported, but refused this request (sense 5/24/00)
    ...

- Sense 5/20 is `not supported`. Sense 5/24, 5/25 or 5/26 is `supported, but refused this request`. For settings and Iomega pages, where the opcode itself is known, 5/24 is `no such page`. Any other sense or SCSI status is printed as it is.
- A reply is interpreted only if it passes a check: the disk status must contain the last block number and block size that READ CAPACITY gave, at the published offsets or two bytes earlier (the older form). Mode pages are found by walking the page list with bounds checks. Otherwise only the hex is shown.
- Data that comes together with an error is still shown, followed by the error.
- READ LONG is asked last, because a drive that sends data anyway ends the run.
- A link error or timeout resets the drive, prints the message and ends the command, so one bad query can't cascade. After every run, TEST UNIT READY must succeed.
- Any key cancels.

## Code

- `ppa.c`: if the drive asks to send status while command bytes remain, stop sending, read the status and finish normally. If that status is GOOD, the command was never complete: treat it as an unexpected phase.
- `disk.c`: `disk_query(id, cdb, len, buf, cap)`, where a shorter reply is not an error.
- `features.c` (new): the list, interpretation and printing. `zip.c` lends it the shared start and end.
- `fake_zip`: answers per query (reply, sense, early status), and still records an error for any command outside the known lists.

## Tests

Every listed CDB byte for byte; early status after each number of command bytes; each kind of answer; old and new status layouts; malformed and truncated replies (with ASan); link error midway, then a working command; cancel.

## Hardware check

Run `zip`, `disk`, then `features` twice with a disk whose contents don't matter; compare the runs. The health counters must not change. Then `disk` and `read 0` again.

## Results on the real drive

Z100P2, firmware J.03, a healthy Mac-formatted disk, 12 runs on 2026-12-28.

| Query | Answer |
|---|---|
| Iomega disk status | 63 bytes, new form. Spares 126 and 126, replaced 0 and 0 |
| Iomega format status | 64 bytes, layout unknown |
| Error recovery page 01 | `C8 16`: ARRE on, TB off, 22 read retries. Changeable mask `EF FF`: ARRE, TB and retries, and also DCR (turn off error correction) |
| Iomega page 2F | `5C 0F FF 0F`, the published defaults. Changeable mask `FD FF FF 0F` |
| All pages | 01, 02, 2F |
| Defect list, physical sector format | Supported. Length varies between runs (1880 to 1928 bytes, always whole 8-byte entries). Cause unknown |
| READ BUFFER | Supported, 23,552 bytes |
| READ LONG | Accepted with length 0. Not yet shown to return data |
| Log pages | Not supported |

All other answers were identical in all 12 runs, the health counters did not move, and `zip`, `disk` and `read` still work. "Changeable" is what the drive claims; no setting has been changed yet.

## What comes after

If mode page 01 or 2F is changeable, a later `rescue` mode could turn off automatic replacement on read and choose the number of retries, for the session only. That needs MODE SELECT and its own design.
