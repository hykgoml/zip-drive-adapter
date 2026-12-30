# ZipScope: look at Zip disk images in the browser

Date: 2026-12-29. Status: design approved in conversation; steps 1 and 2 built, work with both real test images (100 MB in under a second).

## Purpose

Show what is on a copied Zip disk and what was lost. The idea comes from [FloppoScope](https://github.com/0ldStaph/FloppoScope), a floppy image viewer; no code is taken from it. ZipScope adds what a Zip rescue needs: the copy status of every block, from the map that `zipimage.py` writes.

One file, `tools/zipscope.html`. Double-click it to open it. Nothing to install, no other files, no network access. It never changes the image.

| Step | Content |
|---|---|
| 1 | Block map (copy status, contents), problem list, block viewer |
| 2 | Partitions and files: Mac (HFS, HFS+) and PC (FAT12, FAT16). Browse, preview, save; which file a block belongs to; list of damaged files |
| 3 | Live view while a disk is being copied |
| later | The same page served over Wi-Fi by a Pico 2 W, reading blocks from the drive |

**Step 1 is done when** it opens both real test images (a complete one, and one with bad spots), its counts agree with the map files, and a 100 MB image is analyzed in a few seconds.

## Ready for Wi-Fi

The page reads the disk only through a source: `{name, size, read(offset, length) -> Promise<Uint8Array>}`. Step 1 has one, for a file. A Wi-Fi source can replace it without changes to the rest. The page stays small (under 100 KB in step 1), so that it fits in the Pico's flash.

## Files

- **Image:** any raw image, up to 2,097,152 blocks (1 GB). A last block that is cut short is shown as such.
- **Map:** optional. GNU ddrescue format; the `# zip ...` comments are used if present. Recognized by its content, not its name.
- Opened with the button or by dropping them on the page, together or one after the other. A new image drops the old map unless both come together.
- **Checks:** a map that names another image, describes a smaller disk than the image, or marks blocks as copied that the image doesn't hold, gives a visible warning. A broken map is refused with the reason.
- The disk's serial number is in the map; the page never shows it, so that screenshots are safe to share.

## Copy status

| Map | Shown as |
|---|---|
| `+` | Copied |
| `?` | Not tried yet |
| `*`, `/`, and the `unconfirmed` read | Failed, not narrowed down: some of these blocks may be fine |
| `-` | Bad block; with `# zip damaged`: damaged data was saved |

If a ddrescue map has areas that don't end on a block boundary, the block gets the worst status in it (bad, failed, not tried, copied).

## Contents

Each copied block gets one class, from its 512 bytes:

| Class | Rule |
|---|---|
| Empty | all bytes are equal |
| Text | at least 90% printable ASCII, tab, CR, LF |
| Dense | byte entropy of 7 bits or more: compressed or encrypted data, some pictures and sound |
| Other data | everything else |

A block that was not copied is **never** shown as empty, although the image holds zeros there. A bad block with saved damaged data also counts as not copied here.

## Screen

- **Totals:** copied (percent), failed, bad, not tried.
- **Map:** 512 blocks per row, all blocks at once; a Zip 100 disk has 384 rows. A switch selects copy status or contents. Pointing at it names the block and its status; clicking selects it.
- **Close-up:** the 512 blocks around the selected one (32 per row) as larger cells, with a symbol for each problem so that color is not the only sign. Arrow keys move the selection.
- **Problem list:** each area that is not copied, with first and last block, size and status. Clicking selects it.
- **Block viewer:** the block's status, and its bytes in hex and text. For a block that was not copied it says so instead of showing zeros. Damaged data is shown with a warning.
- Light and dark, following the system.

## Files on the disk (step 2)

The page's `files` script finds volumes and files and never writes. It reads only what it needs through the source, so it also suits a slow one.

- **Volumes:** from the Apple or PC partition table, else at block 0, else at the usual places (32, 64, 96) with a note. An HFS+ volume inside an HFS volume, as Mac OS made them, is opened directly. FAT32 is recognized but not read.
- **Damage:** a block of a FAT that is missing is taken from the second FAT. If links in a Mac file list are broken, every node is looked at. Whatever can't be read is reported in a note, never silently left out.
- **Each file:** how many of its blocks are missing (only up to the end of its data), and how many bytes have an unknown place.
- **Each block:** the file it belongs to, free space, the disk's own lists, or unknown. Free space may hold remains of deleted files.
- **Screen:** folders, sizes, dates, status; "Damaged only"; a sentence that says where the missing blocks are. Choosing a file shows its blocks on the map and a preview (text, JPEG, PNG, GIF, BMP, otherwise hex). Saving keeps zeros where blocks are missing. The resource fork is saved as a separate file.
- **Not included:** deleted files, FAT32, Mac file formats, passwords.

Results on real images, 2026-12-29:

| Disk | Result |
|---|---|
| PC reference disk (FAT16) | All 97 files identical to what macOS reads. Its 196,186 numbered sectors all have the right address and CRC-32, which also proves the copy itself |
| Mac disk with the damaged area (HFS+ in HFS) | No files, erased in October 2025; macOS agrees, down to the number of free blocks. All 1,728 missing blocks are in free space |

Classic HFS has only been tried with made-up disks.

## Safety

- File contents and names are untrusted: they reach the page only as text (`textContent`), pixels, or pictures of a fixed list of types.
- A content security policy blocks all network access.
- If the image changes on disk while it is open, reading fails; the page says so and asks to open it again.

## Tests

- `tools/test_zipscope.js` (Node's own test runner, no packages): the page's `core` script, which doesn't touch the page itself. Part of ctest if Node is installed.
- `tools/test_zipscope_files.js`: the `files` script, with small disks from `tools/zipscope_disks.js`, damaged in many ways. Also in ctest.
- `tools/test_zipscope_page.js`: the whole page in headless Chrome, with made-up files. Run by hand; not part of ctest.
