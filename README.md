# canoscan8000f

A native macOS driver and app for the **Canon CanoScan 8000F** film/flatbed scanner
(USB `04a9:220f`), which has no driver on modern macOS and is not supported by SANE or VueScan.

Status: **working** – film/slide and flatbed scanning up to 2400 dpi optical, 48-bit (16 bit per
channel) neutral TIFF output, through a tkinter app. The scan engine currently runs Canon's
original PowerPC driver library in an emulator; a native C++ driver is in progress.

## App

```sh
brew install libusb
./run_app.sh
```

1. Choose *Film / slides* or *Flatbed* and press **Preview**.
2. Pick a format (35 mm slide/strip, half frame, 6×4.5, 6×6, 6×7, 6×9, Minox, or free area) and
   click the frames on the preview; drag to adjust.
3. **Scan frames**: default is 2400 dpi, TIFF 16 bit, no auto levels, lamp colour cast removed
   (measured through the lid's calibration window) – a neutral starting point for post-processing.

Frames are found automatically after the preview: slides in mounts, and film strips are cut
into frames by fitting the regular spacing of the gaps between frames. The positions are
remembered, so the next holder can be scanned with the same frames. All frames are read in one
carriage pass.

**Colour negatives** (Film: *Colour negative*): the exposure is set per channel from a quick
measuring pass, so the orange film base is about 60% of full scale in each channel. The negative
is then inverted in density space, with the film base and the densest point measured over the
whole batch, so every frame of a roll gets the same conversion. The result is a flat,
log-encoded positive without the orange mask, meant for post-processing. *Colour negative (raw)*
saves the exposed negative without inversion, for your own conversion tools.

## How it works

The scanner is a Genesys Logic **GL640** USB-to-EPP bridge in front of Canon's scanner ASIC,
controlled through numbered registers. The protocol was reverse engineered from Canon's own
Mac OS X driver (ScanGear CS 8.1.2, PowerPC) – see [re/PROTOCOL.md](re/PROTOCOL.md).

| Path | What |
|---|---|
| `app/` | tkinter app (`main.py`) and scan backend (`backend.py`) |
| `src/gl640.*` | C++ USB transport (libusb): vendor requests, register read/write, bulk transfers |
| `tools/probe.cpp` | lists Canon USB devices and descriptors |
| `tools/status.cpp` | read-only status: carriage, lamps, film adapter, lock |
| `re/emu/` | Unicorn-based PowerPC emulator that runs Canon's original driver library against a simulated (or real) scanner and logs every USB command |
| `re/ghidra_scripts/` | Ghidra headless scripts used for the analysis |
| `re/tools/pefinfo.py` | PEF (Code Fragment Manager) parser |

## Build

```sh
brew install libusb cmake
cmake -S . -B build && cmake --build build
./build/status
```

## Canon files (not included)

Canon's driver is copyrighted and is **not** part of this repository. To reproduce the analysis
or run the emulator you need the original CanoScan 8000F Mac software (`CanoScan_8000F.sit`,
SHA1 `4faafd9fdc94e3eefe40885092ffa84f99d8c672`), extracted with `unar` into `vendor/`, and the
library image exported with Ghidra (`re/ghidra_scripts/ExportImage.java`) into `re/image/`.

## License

Zero-Clause BSD (0BSD) – see [LICENSE](LICENSE): use, copy, modify and distribute freely,
no attribution required. Not affiliated with or endorsed by Canon.

This repository contains only original code. The dependencies are installed separately and
keep their own licences:

| Dependency | Licence | Notes |
|---|---|---|
| [libusb](https://libusb.info) | LGPL-2.1-or-later | linked dynamically (Homebrew) |
| [Unicorn](https://www.unicorn-engine.org) | engine GPL-2.0, Python binding BSD | runs Canon's driver code; a bundled app shipping Unicorn must follow GPL-2.0 for that bundle |
| [PyUSB](https://github.com/pyusb/pyusb) | BSD-3-Clause | |
| [NumPy](https://numpy.org) | BSD-3-Clause | |
| [Pillow](https://python-pillow.org) | MIT-CMU | |
| [tifffile](https://github.com/cgohlke/tifffile) | BSD-3-Clause | |
| Python / Tkinter | PSF / Tcl-Tk licence | |

Canon's driver files are not included and are not covered by this licence: get them from
Canon (see above). The planned native C++ driver will remove the Unicorn dependency.
