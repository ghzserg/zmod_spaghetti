// (C) 2026 ghzserg https://github.com/ghzserg/zmod
// SPDX-License-Identifier: AGPL-3.0-only
#ifndef SPAGHETTI_DETECTORS_H
#define SPAGHETTI_DETECTORS_H

#include <stddef.h>
#include <string.h>

struct roi {
    float x, y, w, h;
};

static inline int printer_roi(const char *printer, struct roi *roi)
{
    const struct roi ad5x = {8, 12, 88, 78}, creator5 = {16, 12, 64, 56};
    if (!strcmp(printer, "ad5m") || !strcmp(printer, "ad5x"))
        *roi = ad5x;
    else if (!strcmp(printer, "creator5"))
        *roi = creator5;
    else
        return -1;
    return 0;
}

#ifdef __cplusplus
extern "C" {
#endif
struct printguard;
struct printguard *printguard_open(const char *param, const char *weights, int light);
void printguard_close(struct printguard *model);
int printguard_score(struct printguard *model, const unsigned char *jpeg, size_t size,
                     struct roi roi, double *score, struct roi *best_tile);
int camera_jpeg(const char *source, unsigned char **jpeg, size_t *size);
int moonraker_printing(const char *url);
int moonraker_extruders(const char *url);
int moonraker_gcode(const char *url, const char *script);
#ifdef __cplusplus
}
#endif
#endif
