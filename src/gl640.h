// USB transport of the CanoScan 8000F: Genesys Logic GL640 bridge (USB -> EPP) in front of the
// scanner chip. Derived from Canon's Mac OS X driver (CNQL2403_Library.shlb, CNQL2403_Driver.bundle).
//
// Every command to the bridge is a vendor request with bRequest=0, wValue=GL640 code:
//   0x82 bulk setup    (OUT, 8 bytes: [dir,0,0x82,0,len_lo,len_hi,0,0], dir 1=write 0=read)
//   0x83 EPP address   (OUT, 1 byte: register number)
//   0x84 EPP data      (IN, 1 byte: reads the selected register)
//   0x85 EPP data      (OUT, 1 byte: writes the selected register)
//   0x8a GPIO          (IN, 1 byte)
//   0x8c bridge register write (OUT, wIndex = register, 1 byte)
//   0x8e connection type (IN, 1 byte: bit 3 = 1 -> USB 1.1)
#pragma once
#include <libusb.h>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "transport.h"

namespace cs8000f {

constexpr uint16_t kVendor = 0x04a9;
constexpr uint16_t kProduct = 0x220f;

struct UsbError : std::runtime_error {
    explicit UsbError(const std::string& what, int code = 0)
        : std::runtime_error(what + (code ? std::string(": ") + libusb_error_name(code) : "")) {}
};

// libusb implementation of Transport
class UsbTransport : public Transport {
public:
    UsbTransport();
    ~UsbTransport() override;
    UsbTransport(const UsbTransport&) = delete;
    UsbTransport& operator=(const UsbTransport&) = delete;

    void controlOut(uint16_t code, uint16_t index, const uint8_t* data, uint16_t len) override;
    void controlIn(uint16_t code, uint16_t index, uint8_t* data, uint16_t len) override;
    void bulkOut(const uint8_t* data, size_t len) override;
    void bulkIn(uint8_t* data, size_t len) override;
    void sleepMs(unsigned ms) override;
    uint32_t ticks() override;

private:
    libusb_context* ctx_ = nullptr;
    libusb_device_handle* h_ = nullptr;
    unsigned timeoutMs_ = 20000;
};

// GL640 protocol on top of any Transport
class Gl640 {
public:
    explicit Gl640(Transport& t) : t_(t) {}
    Transport& transport() { return t_; }

    uint8_t controlRead(uint16_t code);
    void controlWrite(uint16_t code, const uint8_t* data, uint16_t len, uint16_t index = 0);

    uint8_t readRegister(uint8_t reg);
    void writeRegister(uint8_t reg, uint8_t value);
    void selectRegister(uint8_t reg);   // EPP address only (used before RAM transfers)

    void bulkRead(uint8_t* buf, size_t len);
    void bulkWrite(const uint8_t* buf, size_t len);

private:
    void bulkSetup(bool write, size_t len);
    Transport& t_;
};

}  // namespace cs8000f
