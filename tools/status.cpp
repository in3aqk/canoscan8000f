// status: legge (senza scrivere nulla nei registri) lo stato del CanoScan 8000F.
// Registri e bit come li usa il driver Canon (get_*_pXX in CNQL2403_Library.shlb).
#include "gl640.h"
#include <cstdio>

using namespace cs8000f;

static bool bit(uint8_t v, int n) { return (v >> n) & 1; }

int main() {
    try {
        UsbTransport usb;
        Gl640 s(usb);
        uint8_t conn = s.controlRead(0x8e);
        uint8_t gpio = s.controlRead(0x8a);
        std::printf("GL640  connessione 0x%02x (%s)  GPIO 0x%02x\n", conn,
                    bit(conn, 3) ? "USB 1.1" : "USB 2.0", gpio);

        uint8_t r02 = s.readRegister(0x02), r03 = s.readRegister(0x03), r04 = s.readRegister(0x04);
        uint8_t r29 = s.readRegister(0x29), r2a = s.readRegister(0x2a), r2e = s.readRegister(0x2e);
        uint8_t r64 = s.readRegister(0x64);
        std::printf("reg 02=%02x 03=%02x 04=%02x 29=%02x 2a=%02x 2e=%02x 64=%02x\n", r02, r03, r04,
                    r29, r2a, r2e, r64);
        std::printf("carrello a casa      : %s\n", bit(r03, 3) ? "si" : "no");
        std::printf("scansione in corso   : %s\n", bit(r02, 1) ? "si" : "no");
        std::printf("bit MMV (config)     : %d\n", bit(r02, 2));
        std::printf("lampada piano        : %s\n", bit(r29, 4) ? "accesa" : "spenta");
        std::printf("lampada pellicole    : %s\n", bit(r2a, 4) ? "accesa" : "spenta");
        std::printf("adattatore pellicole : %s\n", bit(r2e, 1) ? "non collegato" : "collegato");
        std::printf("blocco carrello      : %s\n", bit(r64, 6) ? "sbloccato" : "BLOCCATO (o registro non ancora inizializzato)");
        std::printf("watchdog             : %u\n", r04);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "errore: %s\n", e.what());
        return 1;
    }
    return 0;
}
