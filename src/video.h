/* SPDX-License-Identifier: MIT */
#ifndef UM_VIDEO_H
#define UM_VIDEO_H
#include "gadget.h"
struct um_display;
struct um_video;
/* One ordered access unit per packet. Decoder state is shared by all P frames. */
int um_video_receive(struct um_video **stream, struct um_display *display,
                     const struct um_geom *geom, const struct um_frame *frame, unsigned reserve);
void um_video_close(struct um_video **stream);
void um_video_report(struct um_video *stream);
#endif
