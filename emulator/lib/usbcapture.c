/* macOS only: make QEMU's usb-host actually take a USB device away from the host's drivers.
 *
 * Loaded into qemu-system-i386 with DYLD_INSERT_LIBRARIES by `g80emu run --phone` when run as
 * root (SHIMS.md H10). Why: QEMU detaches host drivers only for interfaces where
 * libusb_kernel_driver_active() returns 1. On macOS (libusb 1.0.30) that call returns NOT_FOUND
 * right after a configuration change, so QEMU never captures the device, the host's HID driver
 * keeps the iPhone's iAP interface, the interface claim fails and the guest's SET_CONFIGURATION
 * stalls.
 *
 * What works (found by experiment, 2026-11-15, iPhone 05ac:12a8):
 *   - capture = libusb_detach_kernel_driver(): re-enumerates the device with the host's drivers
 *     kept off. Root only. Releasing it again invalidates the handle, so it is never released.
 *   - capture BEFORE SET_CONFIGURATION is useless: the host's drivers bind again when the
 *     configuration changes (claims then fail with ACCESS).
 *   - SET_CONFIGURATION first, then capture: libusb restores the configuration after the
 *     re-enumeration and every interface can be claimed.
 *   - libusb_claim_interface() on an interface the configuration does not have recurses without
 *     end inside libusb (claim <-> set_configuration) once captured, and QEMU probes interfaces
 *     0..15. Such claims are refused here.
 *
 *   cc -dynamiclib -o usbcapture.dylib usbcapture.c -I$(brew --prefix libusb)/include/libusb-1.0 \
 *      -L$(brew --prefix libusb)/lib -lusb-1.0
 */
#include <libusb.h>
#include <stdio.h>
#include <unistd.h>

#define INTERPOSE(new, old) \
    __attribute__((used)) static const struct { const void *n, *o; } interpose_##old \
    __attribute__((section("__DATA,__interpose"))) = { (const void *)&new, (const void *)&old }

static libusb_device_handle *captured;
static int captured_cfg;

static int g80_kernel_driver_active(libusb_device_handle *h, int iface)
{
    (void)h; (void)iface;
    return 0;   /* nothing for QEMU to detach: set_configuration below does the capture */
}
INTERPOSE(g80_kernel_driver_active, libusb_kernel_driver_active);

static int g80_set_configuration(libusb_device_handle *h, int cfg)
{
    int rc;
    if (h == captured && cfg == captured_cfg)
        return 0;                                     /* already there; a repeat would let host drivers back in */
    rc = libusb_set_configuration(h, cfg);
    if (rc != 0 || cfg <= 0)
        return rc;
    usleep(700 * 1000);                               /* interfaces appear asynchronously */
    if (h != captured) {
        int c = libusb_detach_kernel_driver(h, 0);
        fprintf(stderr, "g80 usbcapture: config %d set, capture device -> %d %s\n", cfg, c,
                c ? libusb_error_name(c) : "ok");
        if (c == 0) { captured = h; captured_cfg = cfg; }
        usleep(1500 * 1000);                          /* let the re-enumeration finish */
    } else {
        captured_cfg = cfg;
        fprintf(stderr, "g80 usbcapture: config changed to %d while captured; host drivers may bind\n", cfg);
    }
    return rc;
}
INTERPOSE(g80_set_configuration, libusb_set_configuration);

static int g80_claim_interface(libusb_device_handle *h, int iface)
{
    struct libusb_config_descriptor *conf;
    int n = 0;
    if (libusb_get_active_config_descriptor(libusb_get_device(h), &conf) == 0) {
        n = conf->bNumInterfaces;
        libusb_free_config_descriptor(conf);
    }
    if (iface >= n)
        return LIBUSB_ERROR_NOT_FOUND;
    return libusb_claim_interface(h, iface);
}
INTERPOSE(g80_claim_interface, libusb_claim_interface);

static void g80_close(libusb_device_handle *h)
{
    if (h == captured) { captured = NULL; captured_cfg = 0; }
    libusb_close(h);
}
INTERPOSE(g80_close, libusb_close);
