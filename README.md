# canoscan8000f

A native macOS driver and app for the **Canon CanoScan 8000F** film/flatbed scanner
(USB `04a9:220f`), which has no driver on modern macOS and is not supported by SANE or VueScan.

Status: **working** – film/slide scanning up to 2400 dpi optical, 48-bit (16 bit per channel)
neutral TIFF output, through a tkinter app, on a **native C++ driver** (libusb, no kernel
extension). The native driver re-implements Canon's driver step by step and is verified against
it: replaying sessions recorded from Canon's driver, every USB transfer, clock reading, pause and
image byte is identical. The driver also scans with the film adapter's **infrared LED**, which
the app uses to remove dust and scratches.
The flatbed is native too (lamp warm-up, reference mark search, calibration and scans,
verified the same way, from a cold start as well); `CS8000F_DRIVER=emu` runs Canon's original
PowerPC library in an emulator instead, for comparison.

## App

```sh
brew install libusb cmake
./run_app.sh
```

`./install_app.sh` installs it as **CanoScan 8000F.app** in `/Applications`, with its own copy of
the program, the Python packages and the driver in `~/Library/Application Support/CanoScan8000F/`
(it needs a Python 3 with tkinter, such as the python.org one). Run it again to update the app.

The native driver reads a few constant tables (motor ramps, register defaults) from Canon's
driver library at run time, so the original CanoScan 8000F software is needed once (see
[Canon files](#canon-files-not-included)); it looks for it in `vendor/`, in
`~/Library/Application Support/CanoScan8000F/` or at `$CS8000F_CANON_LIBRARY`.

1. Choose *Film / slides* or *Flatbed* and press **Preview**.
2. Pick a format (35 mm slide/strip, half frame, 6×4.5, 6×6, 6×7, 6×9, Minox, or free area) and
   click the frames on the preview; drag to adjust.
3. **Scan frames**: default is 2400 dpi, TIFF 16 bit, no auto levels, lamp colour cast removed
   (measured through the lid's calibration window) – a neutral starting point for post-processing.

**Preview + detect + scan** does it all in one go with the current settings; if no frame is found it
stops after the preview.

Frames are found automatically after the preview: slides in mounts, and film strips are cut
into frames by fitting the regular spacing of the gaps between frames. The positions are
remembered, so the next holder can be scanned with the same frames. All frames are read in one
carriage pass.

**Colour negatives** (Film: *Colour negative*): the exposure is set per channel from a quick
measuring pass, so the orange film base is about 60% of full scale in each channel. The negative
is then inverted in density space, with the film base and the densest point measured over the
whole batch, so every frame of a roll gets the same conversion. The result is a flat,
log-encoded positive without the orange mask, meant for post-processing. *Colour negative
(finished)* goes on to a ready-to-use positive: black and white point per channel for each frame
(neutral shadows and highlights), density converted back to light, display gamma; it only needs
the usual touches. *Colour negative (raw)* saves the exposed negative without inversion, for your
own conversion tools.

**Black-and-white negatives**, saved as 16-bit greyscale, with the same three choices:
*B&W negative (finished)* gives a ready-to-use positive, *B&W negative* a flat log-encoded
positive for your own curves, *B&W negative (raw)* the uninverted negative. Frame detection
also finds dense negatives and ignores the glow of empty mask windows; frames can always be
placed by hand (*Free area* or a fixed format, click to add, drag to move).

**Photo prints** (*Flatbed*): the preview finds the prints on the bed by themselves (keep a
few millimetres between them and away from the edges of the glass). Film and flatbed remember
their own resolution and format: prints start at 600 dpi, which records everything a
photographic print holds, with *Print 10×15 / 13×18 / 9×13* formats for placing them by hand.

**Help → Editing the scans in Luminar Neo…** (or the *?* button next to *Film*) explains how to
finish each film type in Luminar Neo, and how to invert the *raw* files there.

**Dust removal** (*Remove dust*): after the colour pass the carriage makes a second pass with
the film adapter's infrared LED. Colour film dyes are almost transparent to infrared, dust and
scratches are not, so the IR scan is a map of the defects; they are filled in from the
surrounding pixels before the file is saved (the share of retouched pixels is shown in the
status line). It does not work with black-and-white silver film or Kodachrome, whose image
blocks infrared too (the app warns about this when the option is turned on); chromogenic
black-and-white film (C-41, e.g. Ilford XP2) is dye-based and works. The IR pass takes about as long as the colour pass.

## How it works

The scanner is a Genesys Logic **GL640** USB-to-EPP bridge in front of Canon's scanner ASIC,
controlled through numbered registers. The protocol was reverse engineered from Canon's own
Mac OS X driver (ScanGear CS 8.1.2, PowerPC) – see [re/PROTOCOL.md](re/PROTOCOL.md).

| Path | What |
|---|---|
| `app/` | tkinter app (`main.py`), scan backend (`backend.py`), infrared dust removal (`dust.py`) |
| `src/gl640.*` | C++ USB transport (libusb): vendor requests, register read/write, bulk transfers |
| `src/asic.*` | scanner chip registers (shadowed, named fields) and RAM transfers |
| `src/scanner.*`, `lamp.cpp`, `shading.cpp`, `motor.cpp`, `scan.cpp` | native driver: initialisation, lamp warm-up, AFE/shading calibration, motor tables, scan start and read-out |
| `src/canon_data.*` | reads Canon's constant tables from the user's own copy of the Canon library |
| `src/cs8000f.h`, `capi.cpp` | C interface (`libcs8000f_c.dylib`) used by the app through ctypes |
| `tests/replay_test.cpp` | runs the native driver against a session recorded from Canon's driver (`re/emu/capture.py`) and checks it is identical |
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

Canon's driver is copyrighted and is **not** part of this repository, and neither are its
constant tables: the native driver reads them from your copy at run time. To run the driver,
reproduce the analysis or run the emulator you need the original CanoScan 8000F Mac software (`CanoScan_8000F.sit`,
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
| [Unicorn](https://www.unicorn-engine.org) | engine GPL-2.0, Python binding BSD | optional: only the emulator (analysis, comparison); a bundled app shipping Unicorn must follow GPL-2.0 for that bundle |
| [PyUSB](https://github.com/pyusb/pyusb) | BSD-3-Clause | |
| [NumPy](https://numpy.org) | BSD-3-Clause | |
| [Pillow](https://python-pillow.org) | MIT-CMU | |
| [tifffile](https://github.com/cgohlke/tifffile) | BSD-3-Clause | |
| Python / Tkinter | PSF / Tcl-Tk licence | |

Canon's driver files are not included and are not covered by this licence: get them from
Canon (see above). Film scanning with the native driver does not use Unicorn.
