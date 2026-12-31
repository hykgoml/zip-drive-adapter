# ZipScope app: run the drive from the browser

Date: 2026-12-29. Status: design approved in conversation; being built on branch `app`. Extends [ZipScope](2026-12-29-zipscope-design.md) (its step 3).

## Purpose

Check, copy and eject Zip disks with buttons, and watch the copy on the block map. No typing of commands.

**Done when**, on the user's real drive, double-clicking `ZipScope.command` opens the page, and the page can check the disk, copy it (with pause and continue), show the result, and eject the disk.

Out of scope: writing to disks, use from other computers, several drives, search for erased files.

## Parts

| Part | Job |
|---|---|
| `ZipScope.command` | Double-click it; starts `tools/zipscope.py` with the Mac's own Python |
| `tools/zipscope.py` | Local web server; the only one to use the board. Python standard library, 3.9 or later |
| `tools/zipimage.py` | Does the copying, as its own process, as on the command line. New: `--events` (progress as JSON lines) and `Board.command()` |
| `tools/zipscope.html` | The same page as before. Opened from the server, it also has the drive panel. Opened as a file, it stays without network access |

The copy runs in its own process, so that pausing (SIGINT), errors and restoring the drive's settings work as tested on the real drive.

## Drive panel

- **Check drive:** starts a `rescue serve` session, reads size and spare sectors, ends it. Shows whether the disk has a copy already, recognized by its serial number. Only on request, because every check spins the disk.
- **Copy this disk / Continue the copy:** after a successful check. A new copy needs a name; the default is `Zip disk` and the date. The limit for failed reads (default 10, 1 to 100) is next to it.
- **Pause:** finishes the current read, saves, and restores the drive's settings.
- **Try the bad blocks again:** `--last-resort`. Only when a copy has bad blocks; asks for confirmation, because it is hard on the drive.
- **Eject:** when nothing else is running.
- **Copies:** those in the folder, with the percentage copied. Click to open.
- What `zipimage.py` says is shown as it is, including the advice to turn the drive off and on.

## Live view

`--events` prints after each read: totals, speed, spares, and the areas whose status changed. The page asks for news twice a second and gets the changes since its last question. The image is flushed before each report, so that the page never shows a block as copied with old bytes. Files are looked up again every 30 s and at the end.

## Files

In `~/Documents/Zip Disks` (`--folder` changes it). Existing images are never overwritten. Names: no slashes, no control characters, no leading dot, up to 100 characters.

## Safety

- The server listens on 127.0.0.1 only, on a random port. Every address contains a random key; requests with another host name are refused, and actions also need a header that other web pages can't send.
- It serves only the page, the images and maps in the folder, and the state. The disk's serial number is never sent.
- One thing at a time: check, copy and eject exclude each other.
- When the app is closed (Quit, Ctrl-C, closing its window), a running copy is paused first and the app waits for it. If the app is killed, the copy stops by itself at its next report.
- The app never sends anything to the drive except through `rescue serve` and `eject`.

## Tests

- `tools/test_zipscope_app.py` (part of ctest): the server with `sim_board`, over HTTP.
- `tools/test_zipscope_page.js`: also the drive panel, with the server and `sim_board`, in headless Chrome.
- Code review before the first run on the real drive.
