// probe: trova gli scanner Canon (VID 0x04a9) collegati e stampa i descrittori USB.
// Primo passo del driver CanoScan 8000F: serve a conoscere PID, interfacce ed endpoint.
#include <libusb.h>
#include <cstdio>

static const char* xferType(uint8_t attr) {
    switch (attr & 0x3) {
        case LIBUSB_TRANSFER_TYPE_CONTROL: return "control";
        case LIBUSB_TRANSFER_TYPE_ISOCHRONOUS: return "iso";
        case LIBUSB_TRANSFER_TYPE_BULK: return "bulk";
        default: return "interrupt";
    }
}

int main() {
    libusb_context* ctx = nullptr;
    if (libusb_init(&ctx) != 0) { std::fprintf(stderr, "libusb_init fallito\n"); return 1; }

    libusb_device** list = nullptr;
    ssize_t n = libusb_get_device_list(ctx, &list);
    int found = 0;

    for (ssize_t i = 0; i < n; ++i) {
        libusb_device_descriptor dd{};
        if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != 0x04a9) continue;
        ++found;
        std::printf("Canon %04x:%04x  bus %d addr %d  USB %x.%02x  class %02x\n",
                    dd.idVendor, dd.idProduct, libusb_get_bus_number(list[i]),
                    libusb_get_device_address(list[i]), dd.bcdUSB >> 8, dd.bcdUSB & 0xff,
                    dd.bDeviceClass);

        libusb_device_handle* h = nullptr;
        if (libusb_open(list[i], &h) == 0) {
            unsigned char s[256];
            if (dd.iManufacturer && libusb_get_string_descriptor_ascii(h, dd.iManufacturer, s, sizeof s) > 0)
                std::printf("  produttore: %s\n", s);
            if (dd.iProduct && libusb_get_string_descriptor_ascii(h, dd.iProduct, s, sizeof s) > 0)
                std::printf("  prodotto:   %s\n", s);
            libusb_close(h);
        } else {
            std::printf("  (impossibile aprire il dispositivo per leggere le stringhe)\n");
        }

        libusb_config_descriptor* cfg = nullptr;
        int rc = libusb_get_active_config_descriptor(list[i], &cfg);
        if (rc != 0) rc = libusb_get_config_descriptor(list[i], 0, &cfg);
        if (rc != 0) {
            std::printf("  configurazione non leggibile: %s\n", libusb_error_name(rc));
            continue;
        }
        std::printf("  configurazioni %d, attiva %d interfacce, max potenza %d mA\n",
                    dd.bNumConfigurations, cfg->bNumInterfaces, cfg->MaxPower * 2);
        for (int k = 0; k < cfg->bNumInterfaces; ++k) {
            const libusb_interface& itf = cfg->interface[k];
            for (int a = 0; a < itf.num_altsetting; ++a) {
                const libusb_interface_descriptor& id = itf.altsetting[a];
                std::printf("  interfaccia %d alt %d  class %02x/%02x/%02x\n", id.bInterfaceNumber,
                            id.bAlternateSetting, id.bInterfaceClass, id.bInterfaceSubClass,
                            id.bInterfaceProtocol);
                for (int e = 0; e < id.bNumEndpoints; ++e) {
                    const libusb_endpoint_descriptor& ep = id.endpoint[e];
                    std::printf("    endpoint 0x%02x %-3s %-9s maxpacket %d\n", ep.bEndpointAddress,
                                (ep.bEndpointAddress & 0x80) ? "IN" : "OUT",
                                xferType(ep.bmAttributes), ep.wMaxPacketSize);
                }
            }
        }
        libusb_free_config_descriptor(cfg);
    }

    if (!found) std::printf("Nessuno scanner Canon trovato: collegalo via USB e accendilo.\n");
    libusb_free_device_list(list, 1);
    libusb_exit(ctx);
    return found ? 0 : 2;
}
