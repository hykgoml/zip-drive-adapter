# Standalone Zip station: Pico 2 W with a microSD card

Date: 2026-12-30. Status: draft, waiting for the user's review. Nothing is built yet. Extends [rescue mode](2026-12-28-rescue-design.md) and the [ZipScope app](2026-12-29-zipscope-app-design.md).

## Purpose

Copy and rescue Zip disks without a computer: the board copies to its own microSD card and serves the ZipScope page over Wi-Fi.

**Decided by the user:** a Pico 2 W with an SD card, no Linux computer. It has to be fine to switch it off without shutting it down.

**Done when**, with the board powered from a USB charger, a phone or computer on the same Wi-Fi can check, copy, pause, browse and eject a disk; and when the power can be cut during a copy, and the copy goes on afterwards without losing more than the last few seconds.

Out of scope: writing to Zip disks, use over the internet, several drives, erased-file search.

## Hardware (v0.6 board)

The Pico 2 W has the same pins as the Pico 2 and takes its place. Its Wi-Fi uses GP23, 24, 25 and 29, which the board doesn't use.

| microSD breakout | Pico | Board v0.6 |
|---|---|---|
| CLK | GP26, pin 31 (SPI1 SCK) | not connected |
| MOSI | GP27, pin 32 (SPI1 TX) | not connected |
| MISO | GP28, pin 34 (SPI1 RX) | not connected |
| CS | GP21, pin 27 | WRITE LED |
| 3V3, GND | pins 36, 38 | 10 µF next to the card |

- The breakout must be a plain 3.3 V type. GP26–28 don't tolerate 5 V.
- The WRITE LED (D4) comes out: it would pull on CS, and this firmware never writes to a disk.
- Short wires (under about 10 cm). SPI starts at 400 kHz, then 12 MHz.
- The antenna sits over ground copper on v0.6, so the range may be poor. To be measured.
- **v0.7:** microSD socket, own CS pin or 1-bit SD, no copper under the antenna.

## Firmware

| Part | Job |
|---|---|
| Core 0 | Drive, copying, and the only user of the SD card |
| Core 1 | Wi-Fi and web server. Asks core 0 for data and actions through a queue; never touches drive or card |
| `copy.c` | The rules of `zipimage.py` as portable C: chunks, jumps, trim, scrape, checks after a failure, limits, last resort |
| `map.c` | ddrescue map in memory and on the card, with a fixed number of areas; a copy stops cleanly if it is full |
| `store.c` | Files on the card: FAT32 with FatFs |
| `web.c` | The page (compressed, in flash) and the same requests as `zipscope.py` |

- **One firmware** for both boards if possible: without Wi-Fi or card, it works as today, and `zipimage.py` still works over USB.
- **Running without USB:** today the bus shuts off when USB disconnects. That stays for the test commands. A copy to the card may go on without USB.
- Status without a page: READY blinks while copying, stays on when done, and blinks fast after a problem.

## Switching off at any time

- The image file gets its full size, in one piece, before the first read. After that, the file system's own tables don't change during a copy.
- The map is saved every few seconds, in turn to two files, each with a counter and a checksum. After a power cut, the newest valid one counts.
- Order: image data, then sync, then the map. So the map never claims more than the image holds.
- The page shows blocks that aren't copied as such, whatever old data the card has there.
- When a copy is paused or finished, the usual `.map` file is written, so the card can be read in a Mac, and `zipimage.py` can go on with it.
- **If only the board loses power,** the drive may keep the rescue settings. Every session starts with a reset, which restores them. The page also says to turn the drive off and on.
- **What this can't prevent:** a cheap card can damage itself when it loses power while writing. Use a good brand, and copy important images to a computer.

## Wi-Fi and safety

- Setup over the USB console: `wifi` asks for the network and its password and stores them in the Pico's flash. They are never printed, and never on the SD card.
- The page is at `http://zipscope.local`. It needs a password, set during setup. Actions also need the header that `zipscope.py` uses.
- **No encryption:** others on the same Wi-Fi could listen in. For home networks only; never open it to the internet.
- The list of allowed drive commands in `ppa.c` stays as it is: no writes, no format. Writes go only to the SD card.
- Existing images are never overwritten.

## Steps

Each one: tests first, code review, then the real drive.

1. **Card and healthy disks.** `sd check`, `copy <name>`, pause, continue, over the USB console. A failed read stops the copy. Works on the current Pico 2 too, for testing.
2. **Bad spots.** The rest of the rules from `zipimage.py`.
3. **Wi-Fi.** Setup, password, page, live map, reading files from the card.
4. **Board v0.7.**

## Tests

- Host tests with `fake_zip` and a simulated card. **Power cuts:** end the simulation after every single card write in turn; each time, the copy must go on and end up right.
- **Same decisions as `zipimage.py`:** both run against the same simulated faults, and must send the same reads and give the same map. This is what protects failing disks from mistakes in the new code.
- Real drive, step 1: the reference disk (R-ZP01) copied to the card must have all 196,186 checksums right and be identical to the Mac's copy. Then cut the power several times during a copy.
- Real drive, step 2: the Mac disk with the bad spot, only after the review.

## Not known yet

- Whether the user's Pico 2 is soldered in or in headers.
- Wi-Fi range on v0.6, and whether the drive's timing is affected by Wi-Fi on the other core.
- How long the card makes the drive wait. This costs speed only: the drive is read on request.
