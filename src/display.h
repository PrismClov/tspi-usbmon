/*
 * DRM/KMS output on the MIPI-DSI panel.
 * SPDX-License-Identifier: MIT
 */
#ifndef UM_DISPLAY_H
#define UM_DISPLAY_H

#include <stdint.h>
#include <stdio.h>

#include "usbmon.h"

struct um_display;

struct um_display *um_display_open(const struct um_config *cfg, int *panel_w, int *panel_h);
/* Back buffer to compose into (XRGB8888). */
uint8_t *um_display_buffer(struct um_display *d, int *pitch);
/* Queue a page flip and wait for the previous one to complete. */
int um_display_compose(struct um_display *d, const uint8_t *src,
                       int sw, int sh, int sp, const struct um_geom *g);
int um_display_compose_dma(struct um_display *d, int fd, int stride, int vstride,
                          int format, const struct um_geom *g);
int um_display_flip(struct um_display *d);
int um_display_flip_tagged(struct um_display *d, int wire);
int um_display_drain(struct um_display *d);
void um_display_set_trace(struct um_display *d, FILE *file);
enum um_yuv_matrix { UM_BT601_LIMITED, UM_BT601_FULL, UM_BT709_LIMITED };
int um_display_compose_video(struct um_display *d, int fd, int stride, int vstride,
                            int format, const struct um_geom *g, enum um_yuv_matrix matrix);
void um_display_close(struct um_display *d);

/* 0..255, -1 leaves it untouched. Returns 0 on success. */
int um_display_set_brightness(int value);

#endif
