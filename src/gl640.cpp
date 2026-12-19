#include "gl640.h"

namespace cs8000f {

namespace {
constexpr uint8_t kReqOut = 0x40;  // vendor, device, host->device
constexpr uint8_t kReqIn = 0xc0;   // vendor, device, device->host
constexpr uint8_t kEpBulkIn = 0x81;
constexpr uint8_t kEpBulkOut = 0x02;
constexpr size_t kBulkChunk = 0xff00;  // il driver Canon spezza i trasferimenti a 0xff00 byte
}  // namespace

Gl640::Gl640() {
    int rc = libusb_init(&ctx_);
    if (rc) throw UsbError("libusb_init", rc);
    h_ = libusb_open_device_with_vid_pid(ctx_, kVendor, kProduct);
    if (!h_) {
        libusb_exit(ctx_);
        throw UsbError("CanoScan 8000F (04a9:220f) non trovato o non apribile");
    }
    libusb_set_auto_detach_kernel_driver(h_, 1);
    rc = libusb_claim_interface(h_, 0);
    if (rc) {
        libusb_close(h_);
        libusb_exit(ctx_);
        throw UsbError("claim interfaccia 0", rc);
    }
}

Gl640::~Gl640() {
    if (h_) {
        libusb_release_interface(h_, 0);
        libusb_close(h_);
    }
    if (ctx_) libusb_exit(ctx_);
}

uint8_t Gl640::controlRead(uint16_t code) {
    uint8_t b = 0;
    int rc = libusb_control_transfer(h_, kReqIn, 0, code, 0, &b, 1, timeoutMs_);
    if (rc != 1) throw UsbError("control read 0x" + std::to_string(code), rc < 0 ? rc : 0);
    return b;
}

void Gl640::controlWrite(uint16_t code, const uint8_t* data, uint16_t len) {
    int rc = libusb_control_transfer(h_, kReqOut, 0, code, 0, const_cast<uint8_t*>(data), len,
                                     timeoutMs_);
    if (rc != len) throw UsbError("control write 0x" + std::to_string(code), rc < 0 ? rc : 0);
}

uint8_t Gl640::readRegister(uint8_t reg) {
    controlWrite(0x83, &reg, 1);
    return controlRead(0x84);
}

void Gl640::writeRegister(uint8_t reg, uint8_t value) {
    controlWrite(0x83, &reg, 1);
    controlWrite(0x85, &value, 1);
}

void Gl640::bulkSetup(bool write, size_t len) {
    uint8_t setup[8] = {static_cast<uint8_t>(write ? 1 : 0), 0, 0x82, 0,
                        static_cast<uint8_t>(len & 0xff), static_cast<uint8_t>(len >> 8), 0, 0};
    controlWrite(0x82, setup, sizeof setup);
}

void Gl640::bulkRead(uint8_t* buf, size_t len) {
    while (len) {
        size_t n = len < kBulkChunk ? len : kBulkChunk;
        bulkSetup(false, n);
        int got = 0;
        int rc = libusb_bulk_transfer(h_, kEpBulkIn, buf, static_cast<int>(n), &got, timeoutMs_);
        if (rc || static_cast<size_t>(got) != n) throw UsbError("bulk read", rc);
        buf += n;
        len -= n;
    }
}

void Gl640::bulkWrite(const uint8_t* buf, size_t len) {
    while (len) {
        size_t n = len < kBulkChunk ? len : kBulkChunk;
        bulkSetup(true, n);
        int put = 0;
        int rc = libusb_bulk_transfer(h_, kEpBulkOut, const_cast<uint8_t*>(buf),
                                      static_cast<int>(n), &put, timeoutMs_);
        if (rc || static_cast<size_t>(put) != n) throw UsbError("bulk write", rc);
        buf += n;
        len -= n;
    }
}

}  // namespace cs8000f
