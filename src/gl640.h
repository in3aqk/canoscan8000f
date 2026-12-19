// Trasporto USB del CanoScan 8000F: ponte Genesys Logic GL640 (USB -> EPP) davanti al chip dello scanner.
// Ricavato dal driver Canon per Mac OS X (CNQL2403_Library.shlb, CNQL2403_Driver.bundle).
//
// Ogni comando al ponte e' una vendor request con bRequest=0, wValue=codice GL640, wIndex=0:
//   0x82 bulk setup   (OUT, 8 byte: [dir,0,0x82,0,len_lo,len_hi,0,0], dir 1=scrittura 0=lettura)
//   0x83 indirizzo EPP (OUT, 1 byte: numero di registro)
//   0x84 dato EPP     (IN, 1 byte: legge il registro selezionato)
//   0x85 dato EPP     (OUT, 1 byte: scrive il registro selezionato)
//   0x8a GPIO         (IN, 1 byte)
//   0x8e tipo di connessione (IN, 1 byte: bit 3 = 1 -> USB 1.1, 0 -> USB 2.0 secondo il driver)
#pragma once
#include <libusb.h>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace cs8000f {

constexpr uint16_t kVendor = 0x04a9;
constexpr uint16_t kProduct = 0x220f;

struct UsbError : std::runtime_error {
    explicit UsbError(const std::string& what, int code = 0)
        : std::runtime_error(what + (code ? std::string(": ") + libusb_error_name(code) : "")) {}
};

class Gl640 {
public:
    Gl640();
    ~Gl640();
    Gl640(const Gl640&) = delete;
    Gl640& operator=(const Gl640&) = delete;

    uint8_t controlRead(uint16_t code);
    void controlWrite(uint16_t code, const uint8_t* data, uint16_t len);

    uint8_t readRegister(uint8_t reg);
    void writeRegister(uint8_t reg, uint8_t value);

    void bulkRead(uint8_t* buf, size_t len);
    void bulkWrite(const uint8_t* buf, size_t len);

private:
    void bulkSetup(bool write, size_t len);

    libusb_context* ctx_ = nullptr;
    libusb_device_handle* h_ = nullptr;
    unsigned timeoutMs_ = 5000;
};

}  // namespace cs8000f
