# canoscan8000f

A native macOS driver and app for the **Canon CanoScan 8000F** film/flatbed scanner
(USB `04a9:220f`), which has no driver on modern macOS and is not supported by SANE or VueScan.

Status: **work in progress** – USB transport decoded and talking to the scanner; scanning not done yet.

## How it works

The scanner is a Genesys Logic **GL640** USB-to-EPP bridge in front of Canon's scanner ASIC,
controlled through numbered registers. The protocol was reverse engineered from Canon's own
Mac OS X driver (ScanGear CS 8.1.2, PowerPC) – see [re/PROTOCOL.md](re/PROTOCOL.md).

| Path | What |
|---|---|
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

MIT – see [LICENSE](LICENSE). Not affiliated with or endorsed by Canon.
