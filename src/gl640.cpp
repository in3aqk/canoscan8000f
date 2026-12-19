#include "gl640.h"

#include <chrono>
#include <thread>

namespace cs8000f {

namespace {
constexpr uint8_t kReqOut = 0x40;  // vendor, device, host->device
constexpr uint8_t kReqIn = 0xc0;   // vendor, device, device->host
constexpr uint8_t kEpBulkIn = 0x81;
constexpr uint8_t kEpBulkOut = 0x02;
constexpr size_t kBulkChunk = 0xff00;  // Canon's driver splits transfers at 0xff00 bytes
}  // namespace

// ------------------------------------------------------------------ UsbTransport
UsbTransport::UsbTransport() {
    int rc = libusb_init(&ctx_);
    if (rc) throw UsbError("libusb_init", rc);
    h_ = libusb_open_device_with_vid_pid(ctx_, kVendor, kProduct);
    if (!h_) {
        libusb_exit(ctx_);
        throw UsbError("CanoScan 8000F (04a9:220f) not found or busy");
    }
    libusb_set_auto_detach_kernel_driver(h_, 1);
    libusb_set_configuration(h_, 1);  // may fail if already configured: harmless
    rc = libusb_claim_interface(h_, 0);
    if (rc) {
        libusb_close(h_);
        libusb_exit(ctx_);
        throw UsbError("claim interface 0", rc);
    }
}

UsbTransport::~UsbTransport() {
    if (h_) {
        libusb_release_interface(h_, 0);
        libusb_close(h_);
    }
    if (ctx_) libusb_exit(ctx_);
}

void UsbTransport::controlOut(uint16_t code, uint16_t index, const uint8_t* data, uint16_t len) {
    int rc = libusb_control_transfer(h_, kReqOut, 0, code, index, const_cast<uint8_t*>(data), len,
                                     timeoutMs_);
    if (rc != len) throw UsbError("control write 0x" + std::to_string(code), rc < 0 ? rc : 0);
}

void UsbTransport::controlIn(uint16_t code, uint16_t index, uint8_t* data, uint16_t len) {
    int rc = libusb_control_transfer(h_, kReqIn, 0, code, index, data, len, timeoutMs_);
    if (rc != len) throw UsbError("control read 0x" + std::to_string(code), rc < 0 ? rc : 0);
}

void UsbTransport::bulkOut(const uint8_t* data, size_t len) {
    int put = 0;
    int rc = libusb_bulk_transfer(h_, kEpBulkOut, const_cast<uint8_t*>(data), int(len), &put,
                                  timeoutMs_);
    if (rc || size_t(put) != len) throw UsbError("bulk write", rc);
}

void UsbTransport::bulkIn(uint8_t* data, size_t len) {
    size_t done = 0;
    while (done < len) {
        int got = 0;
        int rc = libusb_bulk_transfer(h_, kEpBulkIn, data + done, int(len - done), &got, timeoutMs_);
        if (rc) throw UsbError("bulk read", rc);
        done += size_t(got);
    }
}

void UsbTransport::sleepMs(unsigned ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

uint32_t UsbTransport::ticks() {
    using namespace std::chrono;
    return uint32_t(duration<double>(steady_clock::now().time_since_epoch()).count() * 60.0);
}

// ------------------------------------------------------------------ Gl640
uint8_t Gl640::controlRead(uint16_t code) {
    uint8_t b = 0;
    t_.controlIn(code, 0, &b, 1);
    return b;
}

void Gl640::controlWrite(uint16_t code, const uint8_t* data, uint16_t len, uint16_t index) {
    t_.controlOut(code, index, data, len);
}

void Gl640::selectRegister(uint8_t reg) { t_.controlOut(0x83, 0, &reg, 1); }

uint8_t Gl640::readRegister(uint8_t reg) {
    selectRegister(reg);
    return controlRead(0x84);
}

void Gl640::writeRegister(uint8_t reg, uint8_t value) {
    selectRegister(reg);
    t_.controlOut(0x85, 0, &value, 1);
}

void Gl640::bulkSetup(bool write, size_t len) {
    uint8_t setup[8] = {uint8_t(write ? 1 : 0), 0, 0x82, 0, uint8_t(len & 0xff), uint8_t(len >> 8),
                        0, 0};
    t_.controlOut(0x82, 0, setup, sizeof setup);
}

void Gl640::bulkRead(uint8_t* buf, size_t len) {
    while (len) {
        size_t n = len < kBulkChunk ? len : kBulkChunk;
        bulkSetup(false, n);
        t_.bulkIn(buf, n);
        buf += n;
        len -= n;
    }
}

void Gl640::bulkWrite(const uint8_t* buf, size_t len) {
    while (len) {
        size_t n = len < kBulkChunk ? len : kBulkChunk;
        bulkSetup(true, n);
        t_.bulkOut(buf, n);
        buf += n;
        len -= n;
    }
}

}  // namespace cs8000f
