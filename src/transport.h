// USB transport seen by the driver: the four kinds of transfer the GL640 bridge understands.
// The real implementation is Gl640 (libusb); tests use a recorded session instead.
#pragma once
#include <cstddef>
#include <cstdint>

namespace cs8000f {

class Transport {
public:
    virtual ~Transport() = default;
    // vendor request, bRequest 0, wValue = GL640 code, wIndex = index
    virtual void controlOut(uint16_t code, uint16_t index, const uint8_t* data, uint16_t len) = 0;
    virtual void controlIn(uint16_t code, uint16_t index, uint8_t* data, uint16_t len) = 0;
    // raw bulk endpoint transfers (the 0x82 setup is sent separately with controlOut)
    virtual void bulkOut(const uint8_t* data, size_t len) = 0;
    virtual void bulkIn(uint8_t* data, size_t len) = 0;
    // waits go through the transport so a replay can skip them
    virtual void sleepMs(unsigned ms) = 0;
    // Mac OS TickCount (60 Hz), the clock Canon's timing logic is written against
    virtual uint32_t ticks() = 0;
};

}  // namespace cs8000f
