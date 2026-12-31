<p align="center"><img src="art/IckSticker.png" width="220" alt="Ick: Don't Copy That Floppy, Poison!"></p>

# Zip Drive Adapter

This adapter lets you plug a **parallel-port Iomega Zip 100** into a modern computer over USB. A Raspberry Pi Pico 2 (RP2350) speaks the Zip's PPA protocol on the parallel side, and the computer sees a USB mass-storage device.

<p align="center"><a href="https://retrorecoveryrestore.com/"><img src="art/qr_retrorecoveryrestore.png" width="120" alt="QR code: retrorecoveryrestore.com"></a><br><a href="https://retrorecoveryrestore.com/">retrorecoveryrestore.com</a></p>

## Working on a real Zip 100
<p align="center">
  <img src="images/photo_v0.6_on_zip100.jpg" width="42%" alt="The assembled board plugged straight into the back of a blue Iomega Zip 100 drive, with a Zip disk inside">
  &nbsp;
  <img src="images/photo_v0.6_assembled.jpg" width="54%" alt="The assembled v0.6 board: Pico 2, three SN74LVC245AN chips, resistors, status LEDs and the DB25 connector">
</p>
<p align="center"><sub>Board v0.6, soldered and running. On the left, it's plugged straight into the "zip" port of a parallel Zip 100 (Z100P2), with no cable between them. It has copied a whole Zip 100 disk twice, and both copies were identical. The PWR LED on this board is red instead of green.</sub></p>

## Board (v0.6)
<p align="center">
  <img src="images/render_v0.6_top.png" width="45%" alt="Board v0.6, top side">
  &nbsp;
  <img src="images/render_v0.6_bottom.png" width="45%" alt="Board v0.6, bottom side">
</p>
<p align="center"><sub>KiCad 3D renders of the bare board in the ordered colours (black solder mask, yellow silkscreen). Top on the left, bottom on the right.</sub></p>

<p align="center"><img src="images/pcbpa_v0.6_assembled.png" width="80%" alt="Board v0.6 assembled, 3D view from PCBPA"></p>
<p align="center"><sub>Assembled preview from PCBPA's 3D view (its default green and white colours), showing the Pico 2 on its headers, the status LEDs and the DB25.</sub></p>

## Status
- **Board v0.6**: built, and passed its electrical bring-up on 2026-12-28: every DB25 signal works in each direction it's used, with no shorts found. The signal-edge check with a logic analyzer is still to do. Results are in [firmware/BRINGUP.md](firmware/BRINGUP.md).
- **Firmware**: a USB serial console that finds a Zip drive, reads its disks and ejects them (works on a real Z100P2). With [tools/zipimage.py](tools/zipimage.py) it copies a whole Zip 100 disk to an image file on a Mac in about 20 minutes; the steps are in [firmware/BRINGUP.md](firmware/BRINGUP.md). It only reads, and never writes to a disk. To browse the files on an image, and see which ones are damaged, open [tools/zipscope.html](tools/zipscope.html) in a browser and drop the image and its map on it. **It doesn't show up as a USB drive yet**; the plan is in [CLAUDE.md](CLAUDE.md).

## ⚠️ Parallel-port devices only
DB25 is just the connector shape, and several incompatible interfaces use it. This board is a **parallel-port (IEEE 1284) host**: 8 bidirectional data lines, 4 control outputs and 5 status inputs, with ground on pins 18–25.

| DB25 device | OK to connect? |
|---|---|
| **Parallel-port devices**: Zip 100 parallel, printers, parallel scanners and drives | ✅ The hardware is compatible. Each device needs its own firmware; the Zip 100 (PPA protocol) is the target. Zip Plus and Zip 250 parallel use a different protocol (IMM). |
| **RS-232 serial on DB25**: modems, terminals | ❌ **Can damage the board.** Serial uses about ±12V, and the 74LVC245 buffers only tolerate roughly −0.5V to 6.5V. |
| **SCSI on DB25**: Mac-style SCSI, *including the SCSI Zip 100* | ❌ **Don't plug it in.** The pinout is completely different, and SCSI puts +5V termination power on pin 25, which this board ties to ground. |

**Check your Zip before you connect it.** The SCSI Zip 100 uses the same DB25 connector as the parallel one. **Both can have two DB25 ports, so don't go by the number of ports.** The SCSI model has SCSI ID and termination switches on the back. The parallel model has no such switches. On the Z100P2 in the photo, the "zip" port that this board plugs into has pins (male), and the port next to it, for a printer, has holes (female).

## Ordering from PCBWay (v0.6)
**Step-by-step guide: [ORDERING.md](ORDERING.md)**, covering every field on PCBWay's quote form, the Gerber upload and the review.

Upload `zipbridge_v0.6_gerbers.zip`, or take it from the [v0.6 release](../../releases/tag/v0.6).

The board is 66 × 79.8 mm with 2 layers, **black solder mask and yellow silkscreen**. Keep those colours: with a light mask and dark silkscreen, the logo and QR code come out inverted.

## Bill of Materials
Every part is through-hole. The parts list, with notes and a [where-to-buy table](BOM.md#where-to-buy), is in [BOM.md](BOM.md), and as a spreadsheet in [BOM.csv](BOM.csv). The three buffers must be SN74**LVC**245AN; other 245 types can damage the Pico.

The board plugs straight into the Zip's port marked "zip", which has pins (checked on a Z100P2); a straight-through DB25 male–female cable also works. You also need a micro-USB cable and the Zip's own power supply. LEDs rated 2.0–2.2V are the most predictable; 3.0–3.2V types should light but vary in brightness (see [BOM.md](BOM.md)). The GPIO map is in [CLAUDE.md](CLAUDE.md#gpio-map).

**Status LEDs** are on the right edge. PWR is lit whenever the board has 3.3V. READY, READ and WRITE are driven by the firmware.

**Footprints:** the Pico 2 and DB25 footprints match KiCad's reference footprints exactly. From v0.4 on, the board edge is placed so the 0.318" DB25's flange sits flush.

## Files
Only the current board is here. Boards v0.1 to v0.5 are in the [`v0.6` tag](../../tree/v0.6); some scripts in `art/` start from them.

| File | What it is |
|---|---|
| `zipbridge_v0.6.kicad_pcb` | Board (KiCad) |
| `zipbridge_v0.6.pcbpa` | The same board in PCBPA |
| `zipbridge_v0.6_gerbers.zip` | Fab files |
| `build.py`, `router.py`, `pour.py` | Board generator: place → route → pour |
| `BOM.md`, `BOM.csv` | Bill of materials |
| `ORDERING.md` | How to order the PCB from PCBWay |
| `models/` | 3D model (STL) of the DB25, used by the `.pcbpa` board's 3D view. Made from KiCad's model by `art/wrl_to_stl.py` |
| `firmware/` | Bring-up firmware for the Pico 2: USB serial console to test every LED, buffer and DB25 signal without a Zip drive. Checklist in `firmware/BRINGUP.md` |
| `images/` | Board renders |
| `art/` | Logo and QR source images, plus `add_artwork.py`, which puts them on the bottom silkscreen |
