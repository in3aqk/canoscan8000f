/* C interface of the native CanoScan 8000F driver (for the Python app, via ctypes).
 *
 * All functions return 0 on success and -1 on error (message: cs_error, Canon's code:
 * cs_error_code). Calls block; cs_cancel may be called from another thread to make the
 * running call fail with code CS_CANCELLED. Coordinates and sizes are in 1/2400 inch.
 */
#ifndef CS8000F_H
#define CS8000F_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CS_CANCELLED 0x1000

typedef struct cs_scanner cs_scanner;

/* Opens the scanner and initialises it (carriage home, registers). canon_library: path of
 * Canon's CNQL2403_Library.shlb or NULL to search the usual places. prefs_dir: folder with the
 * carriage reference positions file CNQ2403w.shd, or NULL. */
cs_scanner* cs_open(const char* canon_library, const char* prefs_dir, char* err, size_t errlen);
void cs_close(cs_scanner* s);

const char* cs_error(cs_scanner* s);
int cs_error_code(cs_scanner* s);
void cs_cancel(cs_scanner* s);

/* Light sources, for cs_lamp and cs_calibrate */
#define CS_FLATBED 0   /* flatbed lamp (reflective originals) */
#define CS_FILM 1      /* film adapter lamp in the lid */
#define CS_INFRARED 2  /* film adapter's IR LED (dust maps) */

/* Light source on: 1 = ready, 0 = still warming up (call again in about a second).
   film_type: Canon's byte for the film adapter (4 = colour positive). */
int cs_lamp(cs_scanner* s, int source, int film_type);

/* Scan set-up. bits: 24 or 48 colour, 16 grey. exposure: gains with 4096 = 1.0. */
int cs_set_scan(cs_scanner* s, unsigned xres, unsigned yres, unsigned x, unsigned y,
                unsigned width, unsigned height, unsigned bits, int exposure,
                unsigned master, unsigned red, unsigned green, unsigned blue);
/* Calibration for the source; the flatbed calibrates for the scan set up with cs_set_scan. */
int cs_calibrate(cs_scanner* s, int source);
int cs_start(cs_scanner* s);
unsigned cs_scan_pixels(cs_scanner* s);
unsigned cs_scan_lines(cs_scanner* s);
/* Image bytes: R G B per pixel (grey: one sample), 16-bit samples big-endian.
   Returns bytes read or -1. */
long cs_read(cs_scanner* s, uint8_t* buf, size_t n);
int cs_end(cs_scanner* s);

#ifdef __cplusplus
}
#endif
#endif
